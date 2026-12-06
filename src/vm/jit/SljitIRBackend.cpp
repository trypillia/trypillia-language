#include "SljitIRBackend.h"

#include <cstdint>
#include <cstring>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "sljitLir.h"

class VM;
extern "C" void jit_make_closure_helper(VM *vm, double *slots, int dst, size_t offset);
extern "C" void jit_deopt_helper(void *vm_ptr);
extern "C" double jit_mod_helper(double a, double b);
extern "C" double jit_call_helper(void *vm_ptr, double callee_val, double *args, int argCount);

extern "C" double aot_add_slow_helper(double a_bits, double b_bits);
extern "C" int aot_values_equal_helper(double a_bits, double b_bits);
extern "C" double aot_get_global_helper(void *vm_ptr, const char *name);
extern "C" void jit_set_global_helper(void *vm_ptr, const char *name, double val_d);
extern "C" double aot_make_string_helper(void *vm_ptr, const char *data, int len);
extern "C" double aot_get_upvalue_helper(void *vm_ptr, int slot);
extern "C" void aot_set_upvalue_helper(void *vm_ptr, int slot, double val_bits);
extern "C" void aot_close_upvalues_helper(double *frameBase, int fromSlot);
extern "C" double aot_build_list_helper(double *elems, int count);
extern "C" double aot_build_map_helper(double *pairs, int count);
extern "C" double aot_index_get_helper(double obj_bits, double idx_bits);
extern "C" double aot_index_set_helper(double obj_bits, double idx_bits, double val_bits);
extern "C" double aot_iter_has_next_helper(double iterable_bits, double idx_bits);
extern "C" double aot_create_class_helper(const char *name, int isAbstract);
extern "C" void aot_inherit_helper(double subclass_bits, double superclass_bits);
extern "C" void aot_mixin_helper(double target_bits, double mixin_bits);
extern "C" void aot_field_modifier_helper(double class_bits, const char *name, int modifier);
extern "C" void aot_bind_method_helper(double class_bits, double method_bits, const char *name, int kind);
extern "C" double aot_property_get_helper(void *vm_ptr, double obj_bits, const char *name_cstr);
extern "C" double aot_property_set_helper(void *vm_ptr, double obj_bits, const char *name_cstr, double val_bits);
extern "C" double aot_get_super_helper(double receiver_bits, double superclass_bits, const char *name_cstr);

namespace trypillia::jit
{

using namespace trypillia::aot;

static const char *internString(const std::string &s)
{
    static auto *pool = new std::set<std::string>();
    return pool->insert(s).first->c_str();
}

static inline sljit_sw slotOff(int slot)
{
    return static_cast<sljit_sw>(slot) * static_cast<sljit_sw>(sizeof(double));
}

// Eagerly closing a local is valid when nothing can change it between
// closure creation and frame exit. Allow the straight-line epilogue emitted
// for named and anonymous functions. Other bodies retain interpreter semantics.
static bool canCloseCaptures(const IRFunction &ir, size_t creation)
{
    const auto &captures = ir.code[creation].upvalDesc;
    for (size_t u = 0; u < captures.size(); u += 2)
    {
        if (!captures[u])
            continue;
        int slot = static_cast<uint8_t>(captures[u + 1]);
        for (size_t i = creation + 1; i < ir.code.size(); ++i)
        {
            const auto &ins = ir.code[i];
            if (ins.op == IROp::Return)
                break;
            if (ins.op == IROp::CallRuntimeVoid && ins.symbol == "jit_set_global_helper")
                continue;
            if (ins.dst != slot && (ins.op == IROp::Move ||
                                    (ins.op == IROp::CallRuntime && ins.symbol == "aot_get_global_helper")))
                continue;
            return false;
        }
    }
    return true;
}

JitFunc SljitIRBackend::compile(const IRFunction &ir)
{
#if (defined(__arm__) && !(defined(__ARM_FP) && ((__ARM_FP & 8) != 0))) || \
    (!(defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE) &&   \
     !(defined(SLJIT_32BIT_ARCHITECTURE) && SLJIT_32BIT_ARCHITECTURE))
    (void)ir;
    return nullptr;
#else
#if !(defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE)
#if defined(SLJIT_BIG_ENDIAN) && SLJIT_BIG_ENDIAN
    constexpr sljit_sw kLoOff = 4;
    constexpr sljit_sw kHiOff = 0;
#else
    constexpr sljit_sw kLoOff = 0;
    constexpr sljit_sw kHiOff = 4;
#endif
#endif
    struct sljit_compiler *c = sljit_create_compiler(nullptr);
    if (!c)
        return nullptr;

    // ABI: double fn(void *vm [S0], double *args [S1], int argCount [S2], double n [FR0])
    sljit_emit_enter(c, 0, SLJIT_ARGS4(F64, W, P, W, F64), 4 | SLJIT_ENTER_FLOAT(4), 3 | SLJIT_ENTER_FLOAT(0), 16);

    std::unordered_map<int, struct sljit_label *> boundLabels;
    std::unordered_map<int, std::vector<struct sljit_jump *>> pendingJumps;
    std::vector<struct sljit_jump *> deoptJumps;

    auto bindLabel = [&](int labelId) {
        struct sljit_label *lbl = sljit_emit_label(c);
        boundLabels[labelId] = lbl;
        auto it = pendingJumps.find(labelId);
        if (it != pendingJumps.end())
        {
            for (auto *j : it->second)
                sljit_set_label(j, lbl);
            pendingJumps.erase(it);
        }
    };

    auto wireJump = [&](struct sljit_jump *j, int labelId) {
        auto it = boundLabels.find(labelId);
        if (it != boundLabels.end())
            sljit_set_label(j, it->second);
        else
            pendingJumps[labelId].push_back(j);
    };

    // Jump to `outJump` if raw 64-bit NaN-boxed value in `slot` is NOT a number.
    auto emitJumpIfNotNumber = [&](int slot, struct sljit_jump **outJump) {
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(slot));
        sljit_emit_op2(c, SLJIT_AND, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN));
        *outJump = sljit_emit_cmp(c, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN));
#else
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(slot) + kHiOff);
        sljit_emit_op2(c, SLJIT_AND32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN >> 32));
        *outJump = sljit_emit_cmp(c, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN >> 32));
#endif
    };

    auto guardNumber = [&](int slot) {
        struct sljit_jump *j = nullptr;
        emitJumpIfNotNumber(slot, &j);
        deoptJumps.push_back(j);
    };

    // Store NaN-boxed bool from SLJIT_R0 (0 or 1) into `slot`.
    auto storeBoxedBool = [&](int slot) {
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
        sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN | TAG_FALSE));
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S1), slotOff(slot), SLJIT_R0, 0);
#else
        sljit_emit_op2(c, SLJIT_ADD32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(TAG_FALSE));
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(slot) + kLoOff, SLJIT_R0, 0);
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(slot) + kHiOff, SLJIT_IMM,
                       static_cast<sljit_sw>(QNAN >> 32));
#endif
    };

#if !(defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE)
    // R0 = (((uint32_t)(lo - TAG_NIL)) >> 1) | (hi ^ (QNAN >> 32))
    // Equals 0 iff val is nil or false (falsy).
    auto computeFalsyMask32 = [&](int slot) {
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(slot) + kLoOff);
        sljit_emit_op2(c, SLJIT_SUB32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(TAG_NIL));
        sljit_emit_op2(c, SLJIT_LSHR32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, 1);
        sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(slot) + kHiOff);
        sljit_emit_op2(c, SLJIT_XOR32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN >> 32));
        sljit_emit_op2(c, SLJIT_OR32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_R1, 0);
    };
#endif

    auto emitJumpIfFalsy = [&](int slot) -> struct sljit_jump * {
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(slot));
        sljit_emit_op2(c, SLJIT_SUB, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN | TAG_NIL));
        return sljit_emit_cmp(c, SLJIT_LESS_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 1);
#else
        computeFalsyMask32(slot);
        return sljit_emit_cmp(c, SLJIT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
#endif
    };

    auto emitJumpIfTruthy = [&](int slot) -> struct sljit_jump * {
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(slot));
        sljit_emit_op2(c, SLJIT_SUB, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(QNAN | TAG_NIL));
        return sljit_emit_cmp(c, SLJIT_GREATER, SLJIT_R0, 0, SLJIT_IMM, 1);
#else
        computeFalsyMask32(slot);
        return sljit_emit_cmp(c, SLJIT_NOT_EQUAL, SLJIT_R0, 0, SLJIT_IMM, 0);
#endif
    };

    for (size_t i = 0; i < ir.code.size(); ++i)
    {
        for (size_t lid = 0; lid < ir.labelTargetInstr.size(); ++lid)
        {
            if (ir.labelTargetInstr[lid] == static_cast<int>(i) && !boundLabels.count(static_cast<int>(lid)))
                bindLabel(static_cast<int>(lid));
        }

        const IRInstr &ins = ir.code[i];
        switch (ins.op)
        {
        case IROp::Nop:
        case IROp::LoadLocal:
        case IROp::LoadArg:
            break;

        case IROp::ConstNum: {
            uint64_t bits = 0;
            std::memcpy(&bits, &ins.immD, sizeof(double));
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_IMM,
                           static_cast<sljit_sw>(bits));
#else
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst) + kLoOff, SLJIT_IMM,
                           static_cast<sljit_sw>(static_cast<uint32_t>(bits & 0xFFFFFFFFu)));
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst) + kHiOff, SLJIT_IMM,
                           static_cast<sljit_sw>(static_cast<uint32_t>(bits >> 32)));
#endif
            break;
        }
        case IROp::ConstStr: {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM,
                           reinterpret_cast<sljit_sw>(internString(ins.strArg)));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.strArg.size()));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3(F64, W, P, W), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_make_string_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }
        case IROp::Move:
        case IROp::StoreLocal:
        case IROp::StoreArg: {
            sljit_sw dstOff = (ins.op == IROp::StoreArg) ? slotOff(ins.slot) : slotOff(ins.dst);
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S1), dstOff, SLJIT_R0, 0);
#else
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1) + 4);
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), dstOff, SLJIT_R0, 0);
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), dstOff + 4, SLJIT_R1, 0);
#endif
            break;
        }
        case IROp::StoreAddr: {
            sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, SLJIT_S1, 0, SLJIT_IMM, slotOff(ins.src1));
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_R0, 0);
#else
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst) + kLoOff, SLJIT_R0, 0);
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst) + kHiOff, SLJIT_IMM, 0);
#endif
            break;
        }

        case IROp::Add: {
            struct sljit_jump *slow1 = nullptr;
            struct sljit_jump *slow2 = nullptr;
            emitJumpIfNotNumber(ins.src1, &slow1);
            emitJumpIfNotNumber(ins.src2, &slow2);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop2(c, SLJIT_ADD_F64, SLJIT_FR1, 0, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR1, 0);
            struct sljit_jump *done = sljit_emit_jump(c, SLJIT_JUMP);

            struct sljit_label *slowLbl = sljit_emit_label(c);
            sljit_set_label(slow1, slowLbl);
            sljit_set_label(slow2, slowLbl);
            // Fall back to deopt if non-number in JIT (preserves VM runtimeError / string concat)
            deoptJumps.push_back(sljit_emit_jump(c, SLJIT_JUMP));

            sljit_set_label(done, sljit_emit_label(c));
            break;
        }
        case IROp::Sub:
        case IROp::Mul:
        case IROp::Div: {
            guardNumber(ins.src1);
            guardNumber(ins.src2);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_s32 op = (ins.op == IROp::Sub) ? SLJIT_SUB_F64
                           : (ins.op == IROp::Mul) ? SLJIT_MUL_F64
                                                   : SLJIT_DIV_F64;
            sljit_emit_fop2(c, op, SLJIT_FR1, 0, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR1, 0);
            break;
        }
        case IROp::Mod: {
            guardNumber(ins.src1);
            guardNumber(ins.src2);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(F64, F64, F64), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&jit_mod_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }

        case IROp::And:
        case IROp::Or:
        case IROp::Xor:
        case IROp::Shl:
        case IROp::Shr: {
            guardNumber(ins.src1);
            guardNumber(ins.src2);
            sljit_emit_fop1(c, SLJIT_CONV_S32_FROM_F64, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_CONV_S32_FROM_F64, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_s32 op = SLJIT_AND32;
            if (ins.op == IROp::Or)
                op = SLJIT_OR32;
            else if (ins.op == IROp::Xor)
                op = SLJIT_XOR32;
            else if (ins.op == IROp::Shl)
                op = SLJIT_MSHL32;
            else if (ins.op == IROp::Shr)
                op = SLJIT_MASHR32;
            sljit_emit_op2(c, op, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_R1, 0);
            sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_S32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_R0, 0);
            break;
        }
        case IROp::BitNot: {
            guardNumber(ins.src1);
            sljit_emit_fop1(c, SLJIT_CONV_S32_FROM_F64, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_op2(c, SLJIT_XOR32, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, -1);
            sljit_emit_fop1(c, SLJIT_CONV_F64_FROM_S32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_R0, 0);
            break;
        }
        case IROp::Neg: {
            guardNumber(ins.src1);
#if defined(SLJIT_64BIT_ARCHITECTURE) && SLJIT_64BIT_ARCHITECTURE
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_op2(c, SLJIT_XOR, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, static_cast<sljit_sw>(SIGN_BIT));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_R0, 0);
#else
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1) + kLoOff);
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_R1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1) + kHiOff);
            sljit_emit_op2(c, SLJIT_XOR32, SLJIT_R1, 0, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(0x80000000u));
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst) + kLoOff, SLJIT_R0, 0);
            sljit_emit_op1(c, SLJIT_MOV32, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst) + kHiOff, SLJIT_R1, 0);
#endif
            break;
        }
        case IROp::Not: {
            struct sljit_jump *isFalsy = emitJumpIfFalsy(ins.src1);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 0);
            struct sljit_jump *done = sljit_emit_jump(c, SLJIT_JUMP);
            sljit_set_label(isFalsy, sljit_emit_label(c));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 1);
            sljit_set_label(done, sljit_emit_label(c));
            storeBoxedBool(ins.dst);
            break;
        }

        case IROp::CmpLt:
        case IROp::CmpLe:
        case IROp::CmpGt:
        case IROp::CmpGe: {
            guardNumber(ins.src1);
            guardNumber(ins.src2);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR2, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_s32 fcmp = SLJIT_ORDERED_LESS;
            if (ins.op == IROp::CmpLe)
                fcmp = SLJIT_ORDERED_LESS_EQUAL;
            else if (ins.op == IROp::CmpGt)
                fcmp = SLJIT_ORDERED_GREATER;
            else if (ins.op == IROp::CmpGe)
                fcmp = SLJIT_ORDERED_GREATER_EQUAL;
            struct sljit_jump *isTrue = sljit_emit_fcmp(c, fcmp, SLJIT_FR1, 0, SLJIT_FR2, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 0);
            struct sljit_jump *done = sljit_emit_jump(c, SLJIT_JUMP);
            sljit_set_label(isTrue, sljit_emit_label(c));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 1);
            sljit_set_label(done, sljit_emit_label(c));
            storeBoxedBool(ins.dst);
            break;
        }
        case IROp::CmpEq:
        case IROp::CmpNe: {
            struct sljit_jump *slow1 = nullptr;
            struct sljit_jump *slow2 = nullptr;
            emitJumpIfNotNumber(ins.src1, &slow1);
            emitJumpIfNotNumber(ins.src2, &slow2);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR2, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            struct sljit_jump *eqJ = sljit_emit_fcmp(c, SLJIT_ORDERED_EQUAL, SLJIT_FR1, 0, SLJIT_FR2, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 0);
            struct sljit_jump *merge1 = sljit_emit_jump(c, SLJIT_JUMP);
            sljit_set_label(eqJ, sljit_emit_label(c));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM, 1);
            struct sljit_jump *merge2 = sljit_emit_jump(c, SLJIT_JUMP);

            struct sljit_label *slowLbl = sljit_emit_label(c);
            sljit_set_label(slow1, slowLbl);
            sljit_set_label(slow2, slowLbl);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(32, F64, F64), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_values_equal_helper));
            sljit_emit_op1(c, SLJIT_MOV_U32, SLJIT_R0, 0, SLJIT_R0, 0);

            struct sljit_label *mergeLbl = sljit_emit_label(c);
            sljit_set_label(merge1, mergeLbl);
            sljit_set_label(merge2, mergeLbl);
            if (ins.op == IROp::CmpNe)
                sljit_emit_op2(c, SLJIT_XOR, SLJIT_R0, 0, SLJIT_R0, 0, SLJIT_IMM, 1);
            storeBoxedBool(ins.dst);
            break;
        }

        case IROp::Jump: {
            wireJump(sljit_emit_jump(c, SLJIT_JUMP), ins.src1);
            break;
        }
        case IROp::JumpIfFalse: {
            wireJump(emitJumpIfFalsy(ins.src1), ins.src2);
            break;
        }
        case IROp::JumpIfTrue: {
            wireJump(emitJumpIfTruthy(ins.src1), ins.src2);
            break;
        }

        case IROp::CallRuntime: {
            if (ins.symbol == "aot_call_helper")
            {
                sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
                sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
                sljit_emit_op2(c, SLJIT_ADD, SLJIT_R1, 0, SLJIT_S1, 0, SLJIT_IMM, slotOff(ins.src1));
                sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.argc));
                sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS4(F64, W, F64, P, W), SLJIT_IMM,
                                 reinterpret_cast<sljit_sw>(&jit_call_helper));
                sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            }
            else if (ins.symbol == "aot_get_global_helper")
            {
                sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
                sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM,
                               reinterpret_cast<sljit_sw>(internString(ins.strArg)));
                sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(F64, W, P), SLJIT_IMM,
                                 reinterpret_cast<sljit_sw>(&aot_get_global_helper));
                sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            }
            else
            {
                sljit_free_compiler(c);
                return nullptr;
            }
            break;
        }
        case IROp::CallRuntimeVoid: {
            if (ins.symbol == "jit_set_global_helper" || ins.symbol == "aot_set_global_helper")
            {
                sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
                sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM,
                               reinterpret_cast<sljit_sw>(internString(ins.strArg)));
                sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
                sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3V(W, P, F64), SLJIT_IMM,
                                 reinterpret_cast<sljit_sw>(&jit_set_global_helper));
            }
            else
            {
                sljit_free_compiler(c);
                return nullptr;
            }
            break;
        }

        case IROp::MakeClosure: {
            if (!canCloseCaptures(ir, i))
            {
                sljit_free_compiler(c);
                return nullptr;
            }
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_S1, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R2, 0, SLJIT_IMM, ins.dst);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R3, 0, SLJIT_IMM, ins.sourceBytecodeOffset);
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS4V(P, P, W, W), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&jit_make_closure_helper));
            break;
        }
        case IROp::GetUpvalue: {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.slot));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(F64, W, W), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_get_upvalue_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }
        case IROp::SetUpvalue: {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.slot));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3V(W, W, F64), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_set_upvalue_helper));
            break;
        }
        case IROp::CloseUpvalue: {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S1, 0);
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.slot));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2V(P, W), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_close_upvalues_helper));
            break;
        }

        case IROp::BuildList:
        case IROp::BuildMap: {
            sljit_emit_op2(c, SLJIT_ADD, SLJIT_R0, 0, SLJIT_S1, 0, SLJIT_IMM, slotOff(ins.src1));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.argc));
            auto fn = (ins.op == IROp::BuildList) ? &aot_build_list_helper : &aot_build_map_helper;
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(F64, P, W), SLJIT_IMM, reinterpret_cast<sljit_sw>(fn));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }
        case IROp::IndexGet:
        case IROp::IterHasNext: {
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            auto fn = (ins.op == IROp::IndexGet) ? &aot_index_get_helper : &aot_iter_has_next_helper;
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(F64, F64, F64), SLJIT_IMM, reinterpret_cast<sljit_sw>(fn));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }
        case IROp::IndexSet: {
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR2, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src3));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3(F64, F64, F64, F64), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_index_set_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }

        case IROp::CreateClass: {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM,
                           reinterpret_cast<sljit_sw>(internString(ins.strArg)));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.immI));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2(F64, P, W), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_create_class_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }
        case IROp::Inherit:
        case IROp::Mixin: {
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            auto fn = (ins.op == IROp::Inherit) ? &aot_inherit_helper : &aot_mixin_helper;
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS2V(F64, F64), SLJIT_IMM, reinterpret_cast<sljit_sw>(fn));
            break;
        }
        case IROp::FieldModifier: {
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM,
                           reinterpret_cast<sljit_sw>(internString(ins.strArg)));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.immI));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3V(F64, P, W), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_field_modifier_helper));
            break;
        }
        case IROp::BindMethod: {
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM,
                           reinterpret_cast<sljit_sw>(internString(ins.strArg)));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM, static_cast<sljit_sw>(ins.immI));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS4V(F64, F64, P, W), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_bind_method_helper));
            break;
        }
        case IROp::PropertyGet: {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM,
                           reinterpret_cast<sljit_sw>(internString(ins.strArg)));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3(F64, W, F64, P), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_property_get_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }
        case IROp::PropertySet: {
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R1, 0, SLJIT_IMM,
                           reinterpret_cast<sljit_sw>(internString(ins.strArg)));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS4(F64, W, F64, P, F64), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_property_set_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }
        case IROp::GetSuper: {
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src2));
            sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_IMM,
                           reinterpret_cast<sljit_sw>(internString(ins.strArg)));
            sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS3(F64, F64, F64, P), SLJIT_IMM,
                             reinterpret_cast<sljit_sw>(&aot_get_super_helper));
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR0, 0);
            break;
        }

        case IROp::Return: {
            if (ins.src1 >= 0)
                sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR0, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            else
                sljit_emit_fset64(c, SLJIT_FR0, 0.0);
            sljit_emit_return(c, SLJIT_MOV_F64, SLJIT_FR0, 0);
            break;
        }

        case IROp::RecursiveBaseCase: {
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_FR1, 0, SLJIT_MEM1(SLJIT_S1), slotOff(ins.src1));
            sljit_emit_fset64(c, SLJIT_FR2, ins.immD);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR2, 0);
            wireJump(sljit_emit_fcmp(c, SLJIT_ORDERED_LESS, SLJIT_FR1, 0, SLJIT_FR2, 0), ins.endLabel);
            sljit_emit_fop1(c, SLJIT_MOV_F64, SLJIT_MEM1(SLJIT_S1), slotOff(ins.dst), SLJIT_FR1, 0);
            wireJump(sljit_emit_jump(c, SLJIT_JUMP), ins.endLabel);
            break;
        }

        default:
            sljit_free_compiler(c);
            return nullptr;
        }
    }

    // Bind any labels pointing past the last IR instruction.
    for (size_t lid = 0; lid < ir.labelTargetInstr.size(); ++lid)
    {
        if (ir.labelTargetInstr[lid] == static_cast<int>(ir.code.size()) && !boundLabels.count(static_cast<int>(lid)))
            bindLabel(static_cast<int>(lid));
    }

    // Default return 0.0
    sljit_emit_fset64(c, SLJIT_FR0, 0.0);
    sljit_emit_return(c, SLJIT_MOV_F64, SLJIT_FR0, 0);

    // Out-of-line deopt stub
    if (!deoptJumps.empty())
    {
        struct sljit_label *deoptLbl = sljit_emit_label(c);
        for (auto *j : deoptJumps)
            sljit_set_label(j, deoptLbl);
        sljit_emit_op1(c, SLJIT_MOV, SLJIT_R0, 0, SLJIT_S0, 0);
        sljit_emit_icall(c, SLJIT_CALL, SLJIT_ARGS1V(W), SLJIT_IMM, reinterpret_cast<sljit_sw>(&jit_deopt_helper));
        sljit_emit_fset64(c, SLJIT_FR0, 0.0);
        sljit_emit_return(c, SLJIT_MOV_F64, SLJIT_FR0, 0);
    }

    if (!pendingJumps.empty())
    {
        sljit_free_compiler(c);
        return nullptr;
    }

    void *code = sljit_generate_code(c, 0, nullptr);
    sljit_free_compiler(c);
    return reinterpret_cast<JitFunc>(code);
#endif
}

} // namespace trypillia::jit
