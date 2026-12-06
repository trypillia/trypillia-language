#include "Arm32ObjectBackend.h"

#include <cstring>
#include <unordered_map>

namespace trypillia::aot::arm32
{

static int32_t slotOff(int slot)
{
    return slot * 8;
}

static constexpr uint32_t kQnanHi = static_cast<uint32_t>(QNAN >> 32);
static constexpr uint32_t kSignHi = static_cast<uint32_t>(SIGN_BIT >> 32);

BackendResult Arm32ObjectBackend::compile(const IRFunction &ir)
{
    BackendResult out;
    out.entrySymbol = ir.name;
    Encoder enc;

    // ---- Prologue (16-byte / 8-byte-aligned stack frame: {r4, r5, r6, lr}) ----
    // r4 = args_ptr (r1), r5 = vm_ptr (r0)
    enc.push(0x4070u); // push {r4, r5, r6, lr}
    enc.movRR(Reg32::R4, Reg32::R1);
    enc.movRR(Reg32::R5, Reg32::R0);

    auto emitEpilogue = [&]() {
        enc.pop(0x8070u); // pop {r4, r5, r6, pc}
    };

    std::unordered_map<int, size_t> labelToOffset;
    int nextLabel = static_cast<int>(ir.labelTargetInstr.size());
    auto newLabel = [&]() { return nextLabel++; };
    auto bindHere = [&](int label) { labelToOffset[label] = enc.currentOffset(); };

    struct ErrStub
    {
        int label;
        int kind;
    };
    std::vector<ErrStub> errStubs;
    auto errLabel = [&](int kind) {
        for (auto &e : errStubs)
            if (e.kind == kind)
                return e.label;
        int l = newLabel();
        errStubs.push_back({l, kind});
        return l;
    };

    // Jump to `label` if raw 64-bit NaN-boxed value in `slot` is NOT a number.
    // Clobbers R0, R1.
    auto jumpIfNotNumber = [&](int slot, int label) {
        enc.ldr32(Reg32::R0, Reg32::R4, slotOff(slot) + 4);
        enc.movRI32(Reg32::R1, kQnanHi);
        enc.andRR(Reg32::R0, Reg32::R0, Reg32::R1);
        enc.cmpRR(Reg32::R0, Reg32::R1);
        enc.bCondLabel(Cond::EQ, label);
    };

    // Store NaN-boxed bool from R0 (0 or 1) into `slot`. Clobbers R0, R1.
    auto storeBoxedBool = [&](int slot) {
        enc.addRI(Reg32::R0, Reg32::R0, TAG_FALSE);
        enc.str32(Reg32::R0, Reg32::R4, slotOff(slot));
        enc.movRI32(Reg32::R1, kQnanHi);
        enc.str32(Reg32::R1, Reg32::R4, slotOff(slot) + 4);
    };

    // Computes R0 = (((uint32_t)(lo - TAG_NIL)) >> 1) | (hi ^ (QNAN >> 32))
    // Setting Z flag: Cond::EQ means falsy (nil or false), Cond::NE means truthy.
    // Clobbers R0, R1, R2.
    auto computeFalsy = [&](int slot) {
        enc.ldr32(Reg32::R0, Reg32::R4, slotOff(slot));
        enc.subRI(Reg32::R0, Reg32::R0, TAG_NIL);
        enc.lsrRI(Reg32::R0, Reg32::R0, 1);
        enc.ldr32(Reg32::R1, Reg32::R4, slotOff(slot) + 4);
        enc.movRI32(Reg32::R2, kQnanHi);
        enc.eorRR(Reg32::R1, Reg32::R1, Reg32::R2);
        enc.orrsRR(Reg32::R0, Reg32::R0, Reg32::R1);
    };

    auto rodataAddr = [&](Reg32 dst, const std::string &name) {
        auto &rod = out.rodata;
        std::string sym;
        for (auto &r : rod)
        {
            if (r.data.size() == name.size() + 1 && std::memcmp(r.data.data(), name.data(), name.size()) == 0)
            {
                sym = r.symbol;
                break;
            }
        }
        if (sym.empty())
        {
            RodataEntry e;
            e.symbol = ir.name + "_str_" + std::to_string(rod.size());
            e.data.assign(name.begin(), name.end());
            e.data.push_back(0);
            rod.push_back(e);
            sym = e.symbol;
        }
        enc.loadSymbolAddr(dst, sym);
    };

    for (size_t i = 0; i < ir.code.size(); ++i)
    {
        for (size_t lid = 0; lid < ir.labelTargetInstr.size(); ++lid)
        {
            if (ir.labelTargetInstr[lid] == static_cast<int>(i) && labelToOffset.count(static_cast<int>(lid)) == 0)
                labelToOffset[static_cast<int>(lid)] = enc.currentOffset();
        }

        const IRInstr &ins = ir.code[i];
        switch (ins.op)
        {
        case IROp::Nop:
            break;

        case IROp::StoreAddr: {
            enc.addRI(Reg32::R0, Reg32::R4, static_cast<uint32_t>(slotOff(ins.src1)));
            enc.str32(Reg32::R0, Reg32::R4, slotOff(ins.dst));
            enc.movRI32(Reg32::R1, 0);
            enc.str32(Reg32::R1, Reg32::R4, slotOff(ins.dst) + 4);
            break;
        }

        case IROp::MakeClosure: {
            // aot_make_closure_with_upvalues_helper(
            //   r0=vm, r1=fn_ptr, r2=name, [sp,#0..7]=meta, [sp,#8]=frame_args, [sp,#12]=upval_desc)
            uint64_t upvalCount = ins.upvalDesc.size() / 2;
            uint64_t accessMod = static_cast<uint64_t>(ins.slot >= 0 ? (ins.slot & 0xFF) : 0);
            uint64_t meta = (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(ins.immI)))) |
                            (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(ins.argc))) << 16) |
                            ((upvalCount & 0xFFFFu) << 32) | (accessMod << 48);
            enc.subRI(Reg32::SP, Reg32::SP, 16);
            enc.movRI32(Reg32::R0, static_cast<uint32_t>(meta & 0xFFFFFFFFu));
            enc.str32(Reg32::R0, Reg32::SP, 0);
            enc.movRI32(Reg32::R0, static_cast<uint32_t>(meta >> 32));
            enc.str32(Reg32::R0, Reg32::SP, 4);
            enc.str32(Reg32::R4, Reg32::SP, 8);
            if (upvalCount > 0)
                rodataAddr(Reg32::R0, ins.upvalDesc);
            else
                enc.movRI32(Reg32::R0, 0);
            enc.str32(Reg32::R0, Reg32::SP, 12);
            enc.movRR(Reg32::R0, Reg32::R5);
            enc.loadSymbolAddr(Reg32::R1, ins.symbol);
            rodataAddr(Reg32::R2, ins.strArg);
            enc.blSymbol("aot_make_closure_with_upvalues_helper");
            enc.addRI(Reg32::SP, Reg32::SP, 16);
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::GetUpvalue: {
            enc.movRR(Reg32::R0, Reg32::R5);
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(ins.slot));
            enc.blSymbol("aot_get_upvalue_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::SetUpvalue: {
            enc.movRR(Reg32::R0, Reg32::R5);
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(ins.slot));
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.blSymbol("aot_set_upvalue_helper");
            break;
        }
        case IROp::CloseUpvalue: {
            enc.movRR(Reg32::R0, Reg32::R4);
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(ins.slot));
            enc.blSymbol("aot_close_upvalues_helper");
            break;
        }
        case IROp::BuildList:
        case IROp::BuildMap: {
            enc.addRI(Reg32::R0, Reg32::R4, static_cast<uint32_t>(slotOff(ins.src1)));
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(ins.argc));
            enc.blSymbol(ins.op == IROp::BuildList ? "aot_build_list_helper" : "aot_build_map_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::IndexGet:
        case IROp::IterHasNext: {
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            enc.blSymbol(ins.op == IROp::IndexGet ? "aot_index_get_helper" : "aot_iter_has_next_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::IndexSet: {
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            enc.ldrD(VReg::D2, Reg32::R4, slotOff(ins.src3));
            enc.blSymbol("aot_index_set_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::CreateClass: {
            rodataAddr(Reg32::R0, ins.strArg);
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(ins.immI));
            enc.blSymbol("aot_create_class_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::Inherit:
        case IROp::Mixin: {
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            enc.blSymbol(ins.op == IROp::Inherit ? "aot_inherit_helper" : "aot_mixin_helper");
            break;
        }
        case IROp::FieldModifier: {
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            rodataAddr(Reg32::R0, ins.strArg);
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(ins.immI));
            enc.blSymbol("aot_field_modifier_helper");
            break;
        }
        case IROp::BindMethod: {
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            rodataAddr(Reg32::R0, ins.strArg);
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(ins.immI));
            enc.blSymbol("aot_bind_method_helper");
            break;
        }
        case IROp::PropertyGet: {
            enc.movRR(Reg32::R0, Reg32::R5);
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            rodataAddr(Reg32::R1, ins.strArg);
            enc.blSymbol("aot_property_get_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::PropertySet: {
            enc.movRR(Reg32::R0, Reg32::R5);
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            rodataAddr(Reg32::R1, ins.strArg);
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            enc.blSymbol("aot_property_set_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::GetSuper: {
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            rodataAddr(Reg32::R0, ins.strArg);
            enc.blSymbol("aot_get_super_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }

        case IROp::ConstNum: {
            uint64_t bits;
            std::memcpy(&bits, &ins.immD, sizeof(double));
            enc.movRI32(Reg32::R0, static_cast<uint32_t>(bits & 0xFFFFFFFFu));
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(bits >> 32));
            enc.str32(Reg32::R0, Reg32::R4, slotOff(ins.dst));
            enc.str32(Reg32::R1, Reg32::R4, slotOff(ins.dst) + 4);
            break;
        }
        case IROp::ConstStr: {
            enc.movRR(Reg32::R0, Reg32::R5);
            rodataAddr(Reg32::R1, ins.strArg);
            enc.movRI32(Reg32::R2, static_cast<uint32_t>(ins.strArg.size()));
            enc.blSymbol("aot_make_string_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }

        case IROp::Move:
        case IROp::StoreLocal:
        case IROp::StoreArg: {
            int dstOff = (ins.op == IROp::StoreArg) ? slotOff(ins.slot) : slotOff(ins.dst);
            enc.ldr32(Reg32::R0, Reg32::R4, slotOff(ins.src1));
            enc.ldr32(Reg32::R1, Reg32::R4, slotOff(ins.src1) + 4);
            enc.str32(Reg32::R0, Reg32::R4, dstOff);
            enc.str32(Reg32::R1, Reg32::R4, dstOff + 4);
            break;
        }
        case IROp::LoadLocal:
        case IROp::LoadArg:
            break;

        case IROp::Add: {
            int slow = newLabel();
            int done = newLabel();
            jumpIfNotNumber(ins.src1, slow);
            jumpIfNotNumber(ins.src2, slow);
            enc.ldrD(VReg::D4, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg32::R4, slotOff(ins.src2));
            enc.faddD(VReg::D4, VReg::D4, VReg::D5);
            enc.strD(VReg::D4, Reg32::R4, slotOff(ins.dst));
            enc.bLabel(done);
            bindHere(slow);
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            enc.blSymbol("aot_add_slow_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            bindHere(done);
            break;
        }
        case IROp::Sub:
        case IROp::Mul:
        case IROp::Div: {
            int err = errLabel(0);
            jumpIfNotNumber(ins.src1, err);
            jumpIfNotNumber(ins.src2, err);
            enc.ldrD(VReg::D4, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg32::R4, slotOff(ins.src2));
            if (ins.op == IROp::Sub)
                enc.fsubD(VReg::D4, VReg::D4, VReg::D5);
            else if (ins.op == IROp::Mul)
                enc.fmulD(VReg::D4, VReg::D4, VReg::D5);
            else
                enc.fdivD(VReg::D4, VReg::D4, VReg::D5);
            enc.strD(VReg::D4, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::Mod: {
            int err = errLabel(0);
            jumpIfNotNumber(ins.src1, err);
            jumpIfNotNumber(ins.src2, err);
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            enc.blSymbol("jit_mod_helper");
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }

        case IROp::And:
        case IROp::Or:
        case IROp::Xor:
        case IROp::Shl:
        case IROp::Shr: {
            int err = errLabel(0);
            jumpIfNotNumber(ins.src1, err);
            jumpIfNotNumber(ins.src2, err);
            enc.ldrD(VReg::D4, Reg32::R4, slotOff(ins.src1));
            enc.vcvtS32FromF64(VReg::D4, VReg::D4);
            enc.vmovGPFromS(Reg32::R0, VReg::D4);
            enc.ldrD(VReg::D5, Reg32::R4, slotOff(ins.src2));
            enc.vcvtS32FromF64(VReg::D5, VReg::D5);
            enc.vmovGPFromS(Reg32::R1, VReg::D5);
            switch (ins.op)
            {
            case IROp::And:
                enc.andRR(Reg32::R0, Reg32::R0, Reg32::R1);
                break;
            case IROp::Or:
                enc.orrRR(Reg32::R0, Reg32::R0, Reg32::R1);
                break;
            case IROp::Xor:
                enc.eorRR(Reg32::R0, Reg32::R0, Reg32::R1);
                break;
            case IROp::Shl:
                // ARM32 lsl uses bits [7:0] of Rs; mask to 0..31 to match VM/x86/ARM64.
                enc.andRI8(Reg32::R1, Reg32::R1, 31);
                enc.lslRR(Reg32::R0, Reg32::R0, Reg32::R1);
                break;
            default:
                // ARM32 asr uses bits [7:0] of Rs; mask to 0..31 to match VM/x86/ARM64.
                enc.andRI8(Reg32::R1, Reg32::R1, 31);
                enc.asrRR(Reg32::R0, Reg32::R0, Reg32::R1);
                break;
            }
            enc.vmovSFromGP(VReg::D4, Reg32::R0);
            enc.vcvtF64FromS32(VReg::D4, VReg::D4);
            enc.strD(VReg::D4, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::BitNot: {
            int err = errLabel(1);
            jumpIfNotNumber(ins.src1, err);
            enc.ldrD(VReg::D4, Reg32::R4, slotOff(ins.src1));
            enc.vcvtS32FromF64(VReg::D4, VReg::D4);
            enc.vmovGPFromS(Reg32::R0, VReg::D4);
            enc.mvnR(Reg32::R0, Reg32::R0);
            enc.vmovSFromGP(VReg::D4, Reg32::R0);
            enc.vcvtF64FromS32(VReg::D4, VReg::D4);
            enc.strD(VReg::D4, Reg32::R4, slotOff(ins.dst));
            break;
        }
        case IROp::Not: {
            computeFalsy(ins.src1);
            enc.cset(Reg32::R0, Cond::EQ);
            storeBoxedBool(ins.dst);
            break;
        }
        case IROp::Neg: {
            int err = errLabel(1);
            jumpIfNotNumber(ins.src1, err);
            enc.ldr32(Reg32::R0, Reg32::R4, slotOff(ins.src1));
            enc.ldr32(Reg32::R1, Reg32::R4, slotOff(ins.src1) + 4);
            enc.movRI32(Reg32::R2, kSignHi);
            enc.eorRR(Reg32::R1, Reg32::R1, Reg32::R2);
            enc.str32(Reg32::R0, Reg32::R4, slotOff(ins.dst));
            enc.str32(Reg32::R1, Reg32::R4, slotOff(ins.dst) + 4);
            break;
        }

        case IROp::CmpLt:
        case IROp::CmpLe:
        case IROp::CmpGt:
        case IROp::CmpGe: {
            int err = errLabel(0);
            jumpIfNotNumber(ins.src1, err);
            jumpIfNotNumber(ins.src2, err);
            enc.ldrD(VReg::D4, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg32::R4, slotOff(ins.src2));
            enc.fcmpD(VReg::D4, VReg::D5);
            Cond c = Cond::MI;
            if (ins.op == IROp::CmpLe)
                c = Cond::LS;
            else if (ins.op == IROp::CmpGt)
                c = Cond::GT;
            else if (ins.op == IROp::CmpGe)
                c = Cond::GE;
            enc.cset(Reg32::R0, c);
            storeBoxedBool(ins.dst);
            break;
        }
        case IROp::CmpEq:
        case IROp::CmpNe: {
            int slow = newLabel();
            int merge = newLabel();
            jumpIfNotNumber(ins.src1, slow);
            jumpIfNotNumber(ins.src2, slow);
            enc.ldrD(VReg::D4, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg32::R4, slotOff(ins.src2));
            enc.fcmpD(VReg::D4, VReg::D5);
            enc.cset(Reg32::R0, Cond::EQ); // false for NaN
            enc.bLabel(merge);
            bindHere(slow);
            enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg32::R4, slotOff(ins.src2));
            enc.blSymbol("aot_values_equal_helper");
            bindHere(merge);
            if (ins.op == IROp::CmpNe)
            {
                enc.movRI32(Reg32::R1, 1);
                enc.eorRR(Reg32::R0, Reg32::R0, Reg32::R1);
            }
            storeBoxedBool(ins.dst);
            break;
        }

        case IROp::Jump: {
            enc.bLabel(ins.src1);
            break;
        }
        case IROp::JumpIfFalse: {
            computeFalsy(ins.src1);
            enc.bCondLabel(Cond::EQ, ins.src2);
            break;
        }
        case IROp::JumpIfTrue: {
            computeFalsy(ins.src1);
            enc.bCondLabel(Cond::NE, ins.src2);
            break;
        }

        case IROp::CallRuntime: {
            const std::string &sym = ins.symbol;
            if (sym == "aot_call_helper")
            {
                enc.movRR(Reg32::R0, Reg32::R5);
                enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
                enc.addRI(Reg32::R1, Reg32::R4, static_cast<uint32_t>(slotOff(ins.src1)));
                enc.movRI32(Reg32::R2, static_cast<uint32_t>(ins.argc));
                enc.blSymbol(sym);
                enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            }
            else if (sym == "aot_get_global_helper")
            {
                enc.movRR(Reg32::R0, Reg32::R5);
                rodataAddr(Reg32::R1, ins.strArg);
                enc.blSymbol(sym);
                enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            }
            else
            {
                out.ok = false;
                out.error = "unsupported runtime helper in AOT ARM32 backend: " + sym;
                return out;
            }
            break;
        }
        case IROp::CallRuntimeVoid: {
            const std::string &sym = ins.symbol;
            if (sym == "jit_set_global_helper" || sym == "aot_set_global_helper")
            {
                enc.movRR(Reg32::R0, Reg32::R5);
                rodataAddr(Reg32::R1, ins.strArg);
                enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
                enc.blSymbol(sym);
            }
            else
            {
                out.ok = false;
                out.error = "unsupported runtime helper in AOT ARM32 backend: " + sym;
                return out;
            }
            break;
        }
        case IROp::CallDirect: {
            if (ins.argc > 0)
            {
                enc.ldrD(VReg::D0, Reg32::R4, slotOff(1));
            }
            else
            {
                enc.movRI32(Reg32::R0, 0);
                enc.movRI32(Reg32::R1, 0);
                enc.vmovDFromGP(VReg::D0, Reg32::R0, Reg32::R1);
            }
            enc.movRR(Reg32::R0, Reg32::R5);
            enc.movRR(Reg32::R1, Reg32::R4);
            enc.movRI32(Reg32::R2, static_cast<uint32_t>(ins.argc));
            enc.blSymbol(ins.symbol);
            enc.strD(VReg::D0, Reg32::R4, slotOff(ins.dst));
            break;
        }

        case IROp::Return: {
            if (ins.src1 >= 0)
            {
                enc.ldrD(VReg::D0, Reg32::R4, slotOff(ins.src1));
            }
            else
            {
                enc.movRI32(Reg32::R0, 0);
                enc.movRI32(Reg32::R1, 0);
                enc.vmovDFromGP(VReg::D0, Reg32::R0, Reg32::R1);
            }
            emitEpilogue();
            break;
        }

        case IROp::RecursiveBaseCase: {
            enc.ldrD(VReg::D4, Reg32::R4, slotOff(ins.src1));
            uint64_t bits;
            std::memcpy(&bits, &ins.immD, sizeof(double));
            enc.movRI32(Reg32::R0, static_cast<uint32_t>(bits & 0xFFFFFFFFu));
            enc.movRI32(Reg32::R1, static_cast<uint32_t>(bits >> 32));
            enc.str32(Reg32::R0, Reg32::R4, slotOff(ins.dst));
            enc.str32(Reg32::R1, Reg32::R4, slotOff(ins.dst) + 4);
            enc.vmovDFromGP(VReg::D5, Reg32::R0, Reg32::R1);
            enc.fcmpD(VReg::D4, VReg::D5);
            enc.bCondLabel(Cond::MI, ins.endLabel);
            enc.strD(VReg::D4, Reg32::R4, slotOff(ins.dst));
            enc.bLabel(ins.endLabel);
            break;
        }

        default:
            out.ok = false;
            out.error = "unsupported IR op in AOT ARM32 backend";
            return out;
        }
    }

    for (size_t lid = 0; lid < ir.labelTargetInstr.size(); ++lid)
    {
        if (ir.labelTargetInstr[lid] == static_cast<int>(ir.code.size()))
            labelToOffset[static_cast<int>(lid)] = enc.currentOffset();
    }

    // Default return 0.0
    enc.movRI32(Reg32::R0, 0);
    enc.movRI32(Reg32::R1, 0);
    enc.vmovDFromGP(VReg::D0, Reg32::R0, Reg32::R1);
    emitEpilogue();

    // Out-of-line runtime error stubs
    for (auto &stub : errStubs)
    {
        bindHere(stub.label);
        enc.movRI32(Reg32::R0, static_cast<uint32_t>(stub.kind));
        enc.blSymbol("aot_type_error_helper");
        enc.udf();
    }

    const auto &pending = enc.pendingJumps();
    std::vector<size_t> byId(static_cast<size_t>(nextLabel), 0);
    for (auto &kv : labelToOffset)
    {
        if (kv.first >= 0 && kv.first < nextLabel)
            byId[static_cast<size_t>(kv.first)] = kv.second;
    }
    for (size_t lid = 0; lid < pending.size(); ++lid)
    {
        if (!pending[lid].empty() && labelToOffset.count(static_cast<int>(lid)) == 0)
        {
            out.ok = false;
            out.error = "internal error: jump to unbound label " + std::to_string(lid);
            return out;
        }
    }
    enc.patchLabels(byId);

    out.code = enc.code();
    out.relocs = enc.relocs();
    out.ok = true;
    return out;
}

BackendResult Arm32ObjectBackend::compileMainStub(const std::string &entrySymbol)
{
    BackendResult out;
    out.entrySymbol = "main";
    Encoder enc;

    enc.push(0x4070u); // push {r4, r5, r6, lr}
    enc.movRR(Reg32::R4, Reg32::R0); // save argc
    enc.movRR(Reg32::R5, Reg32::R1); // save argv

    enc.loadSymbolAddr(Reg32::R0, entrySymbol);
    enc.blSymbol("trypillia_aot_set_entry_fn");

    enc.movRR(Reg32::R0, Reg32::R4); // restore argc
    enc.movRR(Reg32::R1, Reg32::R5); // restore argv
    enc.blSymbol("trypillia_aot_main");

    enc.pop(0x8070u); // pop {r4, r5, r6, pc}

    out.code = enc.code();
    out.relocs = enc.relocs();
    out.ok = true;
    return out;
}

} // namespace trypillia::aot::arm32
