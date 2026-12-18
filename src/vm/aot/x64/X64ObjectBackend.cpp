#include "X64ObjectBackend.h"

#include <cassert>
#include <cstring>
#include <unordered_map>

#include "../Intrinsics.h"

namespace trypillia::aot::x64
{

// =============================================================
// Calling convention (mirrors JITCompiler::compileMathFunction
// in JITCompiler.cpp + Bridge.cpp exactly):
//
//   extern "C" double trypillia_aot_entry(
//       void *vm,         // RDI
//       double *args,     // RSI   -- virtual stack base, locals live here
//       int    argCount,  // EDX
//       double n);        // XMM0  -- implicit "n" / return value
//
// Locals[i] live at args[i*8]. Same layout as the JIT's virtual
// stack; runtime helpers (jit_call_helper, etc.) consume args[]
// exactly the way the JIT does, so the AOT path is binary-compatible
// with all jit_*_helper functions.
//
// Callee-saved: R12 = saved args_ptr, R13 = saved vm_ptr (both pushed in
// the prologue; one more 8-byte adjustment keeps rsp 16-byte aligned).
// Generated code only uses RAX/RCX/RDX/RSI + XMM0-5 as scratch, never RBX/RBP.
// Scratch XMM: XMM4..XMM7 (XMM0..XMM3 used as helper-call ABI
// registers, so we keep our temporaries separate to avoid clobbering
// across call sites).
// =============================================================

using Reg = Reg64;
using XReg = Xmm;

static int32_t slotOff(int slot)
{
    return slot * 8;
}

// Write a 64-bit constant as 4+4 bytes via two MOVMI32. This
// avoids needing an Encoder primitive for "MOVSD xmm, imm64"
// (which doesn't exist in real x86-64) and avoids needing rodata
// for every ConstNum.
static void emitMovImm64ToMem(Encoder &enc, Reg base, int32_t off, uint64_t bits)
{
    int32_t lo = static_cast<int32_t>(bits & 0xffffffff);
    int32_t hi = static_cast<int32_t>((bits >> 32) & 0xffffffff);
    enc.movMI32(base, off, lo);
    enc.movMI32(base, off + 4, hi);
}

BackendResult X64ObjectBackend::compile(const IRFunction &ir, TargetAbi abi)
{
    const bool win64 = (abi == TargetAbi::Win64);
    BackendResult out;
    out.entrySymbol = ir.name;
    Encoder enc;

    // ---- Prologue ----
    // SysV:
    //   push r12; push r13; sub rsp, 8; mov r12, rsi; mov r13, rdi
    // Win64:
    //   push r12; push r13; push rdi; push rsi; sub rsp, 56; mov r12, rdx; mov r13, rcx
    //   (4 pushes = 32B + 56B = 88B; + 8B return address = 96B = 16*6 aligned;
    //    [rsp+0..31] is the 32-byte shadow space, [rsp+32] and [rsp+40] hold stack args 5 & 6.)
    enc.emitByte(0x41);
    enc.emitByte(0x54); // push r12
    enc.emitByte(0x41);
    enc.emitByte(0x55); // push r13
    if (win64)
    {
        enc.emitByte(0x57); // push rdi (callee-saved on Win64)
        enc.emitByte(0x56); // push rsi (callee-saved on Win64)
        enc.subRspI8(56);
        enc.movRR(Reg::R12, Reg::RDX);
        enc.movRR(Reg::R13, Reg::RCX);
    }
    else
    {
        enc.subRspI8(8);
        enc.movRR(Reg::R12, Reg::RSI);
        enc.movRR(Reg::R13, Reg::RDI);
    }

    auto emitEpilogue = [&]() {
        if (win64)
        {
            enc.addRspI8(56);
            enc.emitByte(0x5E); // pop rsi
            enc.emitByte(0x5F); // pop rdi
        }
        else
        {
            enc.addRspI8(8);
        }
        enc.emitByte(0x41);
        enc.emitByte(0x5D); // pop r13
        enc.emitByte(0x41);
        enc.emitByte(0x5C); // pop r12
        enc.ret();
    };

    // Labels: IR labels keep their ids; the backend allocates extra,
    // function-local labels (slow paths, error stubs) above them.
    std::vector<size_t> instrOffsets(ir.code.size(), 0);
    std::unordered_map<int, size_t> labelToOffset;
    int nextLabel = static_cast<int>(ir.labelTargetInstr.size());
    auto newLabel = [&]() { return nextLabel++; };
    auto bindHere = [&](int label) { labelToOffset[label] = enc.currentOffset(); };

    // Out-of-line runtime-error stubs, emitted after the function body.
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

    auto loadRaw = [&](Reg r, int slot) { enc.movRMD(r, Reg::R12, slotOff(slot)); };
    auto storeRaw = [&](int slot, Reg r) { enc.movMRD(Reg::R12, slotOff(slot), r); };

    // Jump to `label` if the raw NaN-boxed value in `r` is NOT a number
    // (i.e. all QNAN bits set). Clobbers RDX and RSI.
    auto jumpIfNotNumber = [&](Reg r, int label) {
        enc.movRR(Reg::RDX, r);
        enc.movRI64(Reg::RSI, QNAN);
        enc.andRR(Reg::RDX, Reg::RSI);
        enc.cmpRR(Reg::RDX, Reg::RSI);
        enc.jccLabel(4, label); // JE
    };
    // RAX = 0/1 -> NaN-boxed false/true, stored to `slot`.
    auto storeBoxedBool = [&](int slot) {
        enc.movRI64(Reg::RCX, QNAN | TAG_FALSE);
        enc.addRR(Reg::RAX, Reg::RCX);
        storeRaw(slot, Reg::RAX);
    };
    // RAX = (value in `slot` is falsy: false or nil) ? 0..1 : >1.  After this
    // `CMP RAX, 1` + JBE/SETBE tests "is falsy" (VM semantics: only false and
    // nil are falsy; 0 and "" are truthy).
    auto computeFalsy = [&](int slot) {
        loadRaw(Reg::RAX, slot);
        enc.movRI64(Reg::RCX, QNAN | TAG_NIL);
        enc.subRR(Reg::RAX, Reg::RCX); // nil -> 0, false -> 1
        enc.cmpRI8(Reg::RAX, 1);
    };
    auto emitCallRuntimeSym = [&](const std::string &sym) { enc.callSymbol(sym); };

    auto rodataLEA = [&](Reg64 reg, const std::string &name) {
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
        enc.leaRipSymbol(reg, sym);
    };

    // 1st pass: walk IR linearly, emit code, record offsets.
    for (size_t i = 0; i < ir.code.size(); ++i)
    {
        // Bind any labels that point to this instr index.
        for (size_t lid = 0; lid < ir.labelTargetInstr.size(); ++lid)
        {
            if (ir.labelTargetInstr[lid] == static_cast<int>(i) && labelToOffset.count(static_cast<int>(lid)) == 0)
                labelToOffset[static_cast<int>(lid)] = enc.currentOffset();
        }
        instrOffsets[i] = enc.currentOffset();

        const IRInstr &ins = ir.code[i];
        switch (ins.op)
        {
        case IROp::Nop:
            break;

        case IROp::StoreAddr: {
            // args[dst] = &args[src1]
            enc.leaRM(Reg::RAX, Reg::R12, slotOff(ins.src1));
            storeRaw(ins.dst, Reg::RAX);
            break;
        }

        case IROp::MakeClosure: {
            // aot_make_closure_with_upvalues_helper(vm, fn_ptr, name, meta, frame_args, upval_desc)
            uint64_t upvalCount = ins.upvalDesc.size() / 2;
            uint64_t accessMod = static_cast<uint64_t>(ins.slot >= 0 ? (ins.slot & 0xFF) : 0);
            uint64_t meta = (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(ins.immI)))) |
                            (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(ins.argc))) << 16) |
                            ((upvalCount & 0xFFFFu) << 32) | (accessMod << 48);
            if (win64)
            {
                enc.movRR(Reg::RCX, Reg::R13);
                enc.leaRipSymbol(Reg::RDX, ins.symbol);
                rodataLEA(Reg::R8, ins.strArg);
                enc.movRI64(Reg::R9, meta);
                enc.movMRD(Reg::RSP, 32, Reg::R12);
                if (upvalCount > 0)
                    rodataLEA(Reg::RAX, ins.upvalDesc);
                else
                    enc.movRI32(Reg::RAX, 0);
                enc.movMRD(Reg::RSP, 40, Reg::RAX);
            }
            else
            {
                enc.movRR(Reg::RDI, Reg::R13);
                enc.leaRipSymbol(Reg::RSI, ins.symbol);
                rodataLEA(Reg::RDX, ins.strArg);
                enc.movRI64(Reg::RCX, meta);
                enc.movRR(Reg::R8, Reg::R12);
                if (upvalCount > 0)
                    rodataLEA(Reg::R9, ins.upvalDesc);
                else
                    enc.movRI32(Reg::R9, 0);
            }
            emitCallRuntimeSym("aot_make_closure_with_upvalues_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::GetUpvalue: {
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
            enc.movRI32(win64 ? Reg::RDX : Reg::RSI, ins.slot);
            emitCallRuntimeSym("aot_get_upvalue_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::SetUpvalue: {
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
            enc.movRI32(win64 ? Reg::RDX : Reg::RSI, ins.slot);
            enc.movsdRM(win64 ? XReg::XMM2 : XReg::XMM0, Reg::R12, slotOff(ins.src1));
            emitCallRuntimeSym("aot_set_upvalue_helper");
            break;
        }
        case IROp::CloseUpvalue: {
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R12);
            enc.movRI32(win64 ? Reg::RDX : Reg::RSI, ins.slot);
            emitCallRuntimeSym("aot_close_upvalues_helper");
            break;
        }
        case IROp::BuildList:
        case IROp::BuildMap: {
            enc.leaRM(win64 ? Reg::RCX : Reg::RDI, Reg::R12, slotOff(ins.src1));
            enc.movRI32(win64 ? Reg::RDX : Reg::RSI, ins.argc);
            emitCallRuntimeSym(ins.op == IROp::BuildList ? "aot_build_list_helper" : "aot_build_map_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::IndexGet:
        case IROp::IterHasNext: {
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            emitCallRuntimeSym(ins.op == IROp::IndexGet ? "aot_index_get_helper" : "aot_iter_has_next_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::IndexSet: {
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            enc.movsdRM(XReg::XMM2, Reg::R12, slotOff(ins.src3));
            emitCallRuntimeSym("aot_index_set_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::CreateClass: {
            rodataLEA(win64 ? Reg::RCX : Reg::RDI, ins.strArg);
            enc.movRI32(win64 ? Reg::RDX : Reg::RSI, ins.immI);
            emitCallRuntimeSym("aot_create_class_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::Inherit:
        case IROp::Mixin: {
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            emitCallRuntimeSym(ins.op == IROp::Inherit ? "aot_inherit_helper" : "aot_mixin_helper");
            break;
        }
        case IROp::FieldModifier: {
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            rodataLEA(win64 ? Reg::RDX : Reg::RDI, ins.strArg);
            enc.movRI32(win64 ? Reg::R8 : Reg::RSI, ins.immI);
            emitCallRuntimeSym("aot_field_modifier_helper");
            break;
        }
        case IROp::BindMethod: {
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            rodataLEA(win64 ? Reg::R8 : Reg::RDI, ins.strArg);
            enc.movRI32(win64 ? Reg::R9 : Reg::RSI, ins.immI);
            emitCallRuntimeSym("aot_bind_method_helper");
            break;
        }
        case IROp::PropertyGet: {
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
            enc.movsdRM(win64 ? XReg::XMM1 : XReg::XMM0, Reg::R12, slotOff(ins.src1));
            rodataLEA(win64 ? Reg::R8 : Reg::RSI, ins.strArg);
            emitCallRuntimeSym("aot_property_get_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::PropertySet: {
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
            enc.movsdRM(win64 ? XReg::XMM1 : XReg::XMM0, Reg::R12, slotOff(ins.src1));
            rodataLEA(win64 ? Reg::R8 : Reg::RSI, ins.strArg);
            enc.movsdRM(win64 ? XReg::XMM3 : XReg::XMM1, Reg::R12, slotOff(ins.src2));
            emitCallRuntimeSym("aot_property_set_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }
        case IROp::GetSuper: {
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            rodataLEA(win64 ? Reg::R8 : Reg::RDI, ins.strArg);
            emitCallRuntimeSym("aot_get_super_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }

        case IROp::ConstNum: {
            // args[dst*8] = raw 64-bit pattern (a number, or a boxed
            // bool/nil), written as two true 32-bit stores.
            uint64_t bits;
            std::memcpy(&bits, &ins.immD, sizeof(double));
            emitMovImm64ToMem(enc, Reg::R12, slotOff(ins.dst), bits);
            break;
        }
        case IROp::ConstStr: {
            // aot_make_string_helper(vm, rodata_ptr, byte_len)
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
            rodataLEA(win64 ? Reg::RDX : Reg::RSI, ins.strArg);
            enc.movRI32(win64 ? Reg::R8 : Reg::RDX, static_cast<int32_t>(ins.strArg.size()));
            emitCallRuntimeSym("aot_make_string_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }

        case IROp::Move:
        case IROp::StoreLocal:
        case IROp::StoreArg: {
            int dstOff = (ins.op == IROp::StoreArg) ? slotOff(ins.slot) : slotOff(ins.dst);
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            enc.movsdMR(Reg::R12, dstOff, XReg::XMM4);
            break;
        }
        case IROp::LoadLocal:
        case IROp::LoadArg:
            (void)ins; // value already lives at args[dst*8]
            break;

        case IROp::Add: {
            int slow = newLabel();
            int done = newLabel();
            loadRaw(Reg::RAX, ins.src1);
            loadRaw(Reg::RCX, ins.src2);
            jumpIfNotNumber(Reg::RAX, slow);
            jumpIfNotNumber(Reg::RCX, slow);
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            enc.addsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src2));
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM4);
            enc.jmpLabel(done);
            bindHere(slow);
            // String concatenation or "Operands must be numbers or strings."
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            emitCallRuntimeSym("aot_add_slow_helper");
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            bindHere(done);
            break;
        }
        case IROp::Sub:
        case IROp::Mul:
        case IROp::Div: {
            int err = errLabel(0);
            loadRaw(Reg::RAX, ins.src1);
            loadRaw(Reg::RCX, ins.src2);
            jumpIfNotNumber(Reg::RAX, err);
            jumpIfNotNumber(Reg::RCX, err);
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            if (ins.op == IROp::Sub)
                enc.subsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src2));
            else if (ins.op == IROp::Mul)
                enc.mulsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src2));
            else
                enc.divsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src2));
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM4);
            break;
        }
        case IROp::Mod: {
            int err = errLabel(0);
            loadRaw(Reg::RAX, ins.src1);
            loadRaw(Reg::RCX, ins.src2);
            jumpIfNotNumber(Reg::RAX, err);
            jumpIfNotNumber(Reg::RCX, err);
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            emitCallRuntimeSym("jit_mod_helper"); // fmod(a, b)
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }

        case IROp::And:
        case IROp::Or:
        case IROp::Xor:
        case IROp::Shl:
        case IROp::Shr: {
            // The VM computes these on int32_t (static_cast<int32_t>(double),
            // 32-bit shifts, arithmetic >>) and converts the int32 result
            // back to double. Use the same 32-bit instructions so results
            // (including overflow and shift-count masking) are identical.
            int err = errLabel(0);
            loadRaw(Reg::RAX, ins.src1);
            loadRaw(Reg::RCX, ins.src2);
            jumpIfNotNumber(Reg::RAX, err);
            jumpIfNotNumber(Reg::RCX, err);
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            enc.cvttsd2si32(Reg::RAX, XReg::XMM4);
            enc.movsdRM(XReg::XMM5, Reg::R12, slotOff(ins.src2));
            enc.cvttsd2si32(Reg::RCX, XReg::XMM5);
            switch (ins.op)
            {
            case IROp::And:
                enc.andRR(Reg::RAX, Reg::RCX);
                break;
            case IROp::Or:
                enc.orRR(Reg::RAX, Reg::RCX);
                break;
            case IROp::Xor:
                enc.xorRR(Reg::RAX, Reg::RCX);
                break;
            case IROp::Shl:
                enc.shl32C(Reg::RAX); // count in CL
                break;
            default:
                enc.sar32C(Reg::RAX);
                break;
            }
            enc.cvtsi2sd32(XReg::XMM4, Reg::RAX);
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM4);
            break;
        }
        case IROp::BitNot: {
            int err = errLabel(1);
            loadRaw(Reg::RAX, ins.src1);
            jumpIfNotNumber(Reg::RAX, err);
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            enc.cvttsd2si32(Reg::RAX, XReg::XMM4);
            enc.xorRI(Reg::RAX, -1);
            enc.cvtsi2sd32(XReg::XMM4, Reg::RAX);
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM4);
            break;
        }
        case IROp::Not: {
            // VM semantics: !x is true for false and nil, false otherwise
            // (numbers, including 0, are truthy).
            computeFalsy(ins.src1);
            enc.setcc(6, Reg::RAX); // SETBE
            enc.movzx8(Reg::RAX, Reg::RAX);
            storeBoxedBool(ins.dst);
            break;
        }
        case IROp::Neg: {
            int err = errLabel(1);
            loadRaw(Reg::RAX, ins.src1);
            jumpIfNotNumber(Reg::RAX, err);
            enc.movRI64(Reg::RCX, SIGN_BIT); // flip the sign bit: exact -x, incl. -0.0
            enc.xorRR(Reg::RAX, Reg::RCX);
            storeRaw(ins.dst, Reg::RAX);
            break;
        }

        case IROp::CmpLt:
        case IROp::CmpLe:
        case IROp::CmpGt:
        case IROp::CmpGe: {
            // Operand order is chosen so that "unordered" (NaN) sets CF=1,
            // which makes SETA/SETAE false — matching C++ `a < b` etc.
            int err = errLabel(0);
            loadRaw(Reg::RAX, ins.src1);
            loadRaw(Reg::RCX, ins.src2);
            jumpIfNotNumber(Reg::RAX, err);
            jumpIfNotNumber(Reg::RCX, err);
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM5, Reg::R12, slotOff(ins.src2));
            if (ins.op == IROp::CmpLt || ins.op == IROp::CmpLe)
                enc.ucomisdRR(XReg::XMM5, XReg::XMM4); // b ? a
            else
                enc.ucomisdRR(XReg::XMM4, XReg::XMM5); // a ? b
            enc.setcc((ins.op == IROp::CmpLt || ins.op == IROp::CmpGt) ? 7 /*A*/ : 3 /*AE*/, Reg::RAX);
            enc.movzx8(Reg::RAX, Reg::RAX);
            storeBoxedBool(ins.dst);
            break;
        }
        case IROp::CmpEq:
        case IROp::CmpNe: {
            // Numbers compare as doubles (NaN != NaN); everything else goes
            // through the VM-equivalent helper (strings by content, bools,
            // nil, otherwise unequal).
            int slow = newLabel();
            int merge = newLabel();
            loadRaw(Reg::RAX, ins.src1);
            loadRaw(Reg::RCX, ins.src2);
            jumpIfNotNumber(Reg::RAX, slow);
            jumpIfNotNumber(Reg::RCX, slow);
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM5, Reg::R12, slotOff(ins.src2));
            enc.ucomisdRR(XReg::XMM4, XReg::XMM5);
            enc.setcc(4, Reg::RAX);   // SETE  (ZF)
            enc.setcc(11, Reg::RCX);  // SETNP (not unordered)
            enc.andRR8(Reg::RAX, Reg::RCX);
            enc.jmpLabel(merge);
            bindHere(slow);
            enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            enc.movsdRM(XReg::XMM1, Reg::R12, slotOff(ins.src2));
            emitCallRuntimeSym("aot_values_equal_helper"); // EAX = 0/1
            bindHere(merge);
            if (ins.op == IROp::CmpNe)
                enc.xorR8I(Reg::RAX, 1);
            enc.movzx8(Reg::RAX, Reg::RAX);
            storeBoxedBool(ins.dst);
            break;
        }

        case IROp::Jump: {
            enc.jmpLabel(ins.src1); // label id travels in src1
            break;
        }
        case IROp::JumpIfFalse: {
            computeFalsy(ins.src1);
            enc.jccLabel(6, ins.src2); // JBE: falsy
            break;
        }
        case IROp::JumpIfTrue: {
            computeFalsy(ins.src1);
            enc.jccLabel(7, ins.src2); // JA: truthy
            break;
        }

        case IROp::CallRuntime: {
            const std::string &sym = ins.symbol;
            if (sym == "aot_call_helper")
            {
                enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
                enc.movsdRM(win64 ? XReg::XMM1 : XReg::XMM0, Reg::R12, slotOff(ins.src1));
                enc.leaRM(win64 ? Reg::R8 : Reg::RSI, Reg::R12, slotOff(ins.src1));
                enc.movRI32(win64 ? Reg::R9 : Reg::RDX, ins.argc);
                emitCallRuntimeSym(sym);
                enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            }
            else if (sym == "aot_get_global_helper")
            {
                enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
                rodataLEA(win64 ? Reg::RDX : Reg::RSI, ins.strArg);
                emitCallRuntimeSym(sym);
                enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            }
            else
            {
                out.ok = false;
                out.error = "unsupported runtime helper in AOT backend: " + sym;
                return out;
            }
            break;
        }
        case IROp::CallRuntimeVoid: {
            const std::string &sym = ins.symbol;
            if (sym == "jit_set_global_helper" || sym == "aot_set_global_helper")
            {
                enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
                rodataLEA(win64 ? Reg::RDX : Reg::RSI, ins.strArg);
                enc.movsdRM(win64 ? XReg::XMM2 : XReg::XMM0, Reg::R12, slotOff(ins.src1));
                emitCallRuntimeSym(sym);
            }
            else
            {
                out.ok = false;
                out.error = "unsupported runtime helper in AOT backend: " + sym;
                return out;
            }
            break;
        }
        case IROp::CallDirect: {
            // Direct call to another AOT function (recursive call).
            // SysV: rdi=vm, rsi=args, edx=argc, xmm0=args[1].
            // Win64: rcx=vm, rdx=args, r8d=argc, xmm3=args[1].
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
            enc.movRR(win64 ? Reg::RDX : Reg::RSI, Reg::R12);
            enc.movRI32(win64 ? Reg::R8 : Reg::RDX, ins.argc);
            XReg nReg = win64 ? XReg::XMM3 : XReg::XMM0;
            if (ins.argc > 0)
                enc.movsdRM(nReg, Reg::R12, slotOff(1));
            else
                enc.xorpsRR(nReg, nReg);
            emitCallRuntimeSym(ins.symbol);
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }

        case IROp::CallNative: {
            // Direct call using the VM stack-window convention: the callee's frame
            // starts at slot `dst` (slot 0 = callee, slots 1.. = arguments).
            enc.leaRM(win64 ? Reg::RDX : Reg::RSI, Reg::R12, slotOff(ins.dst));
            enc.movRR(win64 ? Reg::RCX : Reg::RDI, Reg::R13);
            enc.movRI32(win64 ? Reg::R8 : Reg::RDX, ins.argc);
            emitCallRuntimeSym(ins.symbol);
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM0);
            break;
        }

        case IROp::Intrinsic: {
            // Bare-metal intrinsics. Number args are checked to be real doubles and
            // truncated to integers; results are converted back to doubles.
            // Scratch: RAX, RCX, RDX, RSI, XMM4.
            auto loadIntArg = [&](int slot, Reg dstReg) {
                loadRaw(Reg::RAX, slot);
                jumpIfNotNumber(Reg::RAX, errLabel(0));
                enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(slot));
                enc.cvttsd2siRM(Reg::RAX, XReg::XMM4);
                if (dstReg != Reg::RAX)
                    enc.movRR(dstReg, Reg::RAX);
            };
            auto emitBytes = [&](std::initializer_list<uint8_t> bytes) {
                for (uint8_t b : bytes)
                    enc.emitByte(b);
            };
            auto storeResultFromRax = [&]() {
                emitBytes({0xF2, 0x48, 0x0F, 0x2A, 0xE0}); // cvtsi2sd xmm4, rax
                enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM4);
            };
            switch (static_cast<Intrinsic>(ins.immI))
            {
            case Intrinsic::MemRead8:
                loadIntArg(ins.src1, Reg::RAX);
                emitBytes({0x0F, 0xB6, 0x00}); // movzx eax, byte [rax]
                storeResultFromRax();
                break;
            case Intrinsic::MemRead16:
                loadIntArg(ins.src1, Reg::RAX);
                emitBytes({0x0F, 0xB7, 0x00}); // movzx eax, word [rax]
                storeResultFromRax();
                break;
            case Intrinsic::MemRead32:
                loadIntArg(ins.src1, Reg::RAX);
                emitBytes({0x8B, 0x00}); // mov eax, [rax]
                storeResultFromRax();
                break;
            case Intrinsic::MemWrite8:
                loadIntArg(ins.src1 + 1, Reg::RCX);
                loadIntArg(ins.src1, Reg::RAX);
                emitBytes({0x88, 0x08}); // mov [rax], cl
                break;
            case Intrinsic::MemWrite16:
                loadIntArg(ins.src1 + 1, Reg::RCX);
                loadIntArg(ins.src1, Reg::RAX);
                emitBytes({0x66, 0x89, 0x08}); // mov [rax], cx
                break;
            case Intrinsic::MemWrite32:
                loadIntArg(ins.src1 + 1, Reg::RCX);
                loadIntArg(ins.src1, Reg::RAX);
                emitBytes({0x89, 0x08}); // mov [rax], ecx
                break;
            case Intrinsic::PortIn8:
            case Intrinsic::PortIn16:
            case Intrinsic::PortIn32:
                loadIntArg(ins.src1, Reg::RAX);
                enc.movRR(Reg::RDX, Reg::RAX);
                enc.xorRR(Reg::RAX, Reg::RAX);
                if (static_cast<Intrinsic>(ins.immI) == Intrinsic::PortIn8)
                    emitBytes({0xEC, 0x0F, 0xB6, 0xC0}); // in al,dx ; movzx eax, al
                else if (static_cast<Intrinsic>(ins.immI) == Intrinsic::PortIn16)
                    emitBytes({0x66, 0xED, 0x0F, 0xB7, 0xC0}); // in ax,dx ; movzx eax, ax
                else
                    emitBytes({0xED}); // in eax,dx
                storeResultFromRax();
                break;
            case Intrinsic::PortOut8:
            case Intrinsic::PortOut16:
            case Intrinsic::PortOut32:
                loadIntArg(ins.src1 + 1, Reg::RCX);
                loadIntArg(ins.src1, Reg::RAX);
                enc.movRR(Reg::RDX, Reg::RAX);
                enc.movRR(Reg::RAX, Reg::RCX);
                if (static_cast<Intrinsic>(ins.immI) == Intrinsic::PortOut8)
                    emitBytes({0xEE}); // out dx, al
                else if (static_cast<Intrinsic>(ins.immI) == Intrinsic::PortOut16)
                    emitBytes({0x66, 0xEF}); // out dx, ax
                else
                    emitBytes({0xEF}); // out dx, eax
                break;
            case Intrinsic::CpuCli:
                enc.emitByte(0xFA);
                break;
            case Intrinsic::CpuSti:
                enc.emitByte(0xFB);
                break;
            case Intrinsic::CpuHlt:
                enc.emitByte(0xF4);
                break;
            default:
                out.ok = false;
                out.error = "unknown intrinsic id";
                return out;
            }
            break;
        }

        case IROp::Return: {
            if (ins.src1 >= 0)
                enc.movsdRM(XReg::XMM0, Reg::R12, slotOff(ins.src1));
            else
                enc.xorpsRR(XReg::XMM0, XReg::XMM0);
            emitEpilogue();
            break;
        }

        case IROp::RecursiveBaseCase: {
            // if (args[src1] < immD) { args[dst] = args[src1]; goto endLabel; }
            enc.movsdRM(XReg::XMM4, Reg::R12, slotOff(ins.src1));
            uint64_t bits;
            std::memcpy(&bits, &ins.immD, sizeof(double));
            emitMovImm64ToMem(enc, Reg::R12, slotOff(ins.dst), bits);
            enc.movsdRM(XReg::XMM5, Reg::R12, slotOff(ins.dst));
            enc.ucomisdRR(XReg::XMM5, XReg::XMM4); // threshold ? value
            enc.jccLabel(7, ins.endLabel);         // JA: threshold > value (false for NaN)
            enc.movsdMR(Reg::R12, slotOff(ins.dst), XReg::XMM4);
            enc.jmpLabel(ins.endLabel);
            break;
        }
        default:
            out.ok = false;
            out.error = "unsupported IR op in AOT backend";
            return out;
        } // switch
    } // for

    // Bind "end-of-function" labels (those pointing just past the last instr).
    for (size_t lid = 0; lid < ir.labelTargetInstr.size(); ++lid)
    {
        if (ir.labelTargetInstr[lid] == static_cast<int>(ir.code.size()))
            labelToOffset[static_cast<int>(lid)] = enc.currentOffset();
    }

    // Always terminate the function with a default return, so that falling
    // off the end (or jumping to the end) is well-defined and never runs
    // into the error stubs below.
    enc.xorpsRR(XReg::XMM0, XReg::XMM0);
    emitEpilogue();

    // Out-of-line runtime-error stubs (never return).
    for (auto &stub : errStubs)
    {
        bindHere(stub.label);
        enc.movRI32(win64 ? Reg::RCX : Reg::RDI, stub.kind);
        enc.callSymbol("aot_type_error_helper");
        enc.emitByte(0xCC); // INT3: unreachable
    }

    // Resolve labels. Every label that is the target of a jump MUST be
    // bound; a silently-unresolved label used to produce a zero-length jump.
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

BackendResult X64ObjectBackend::compileFreestandingStart(const std::string &rootSymbol, const std::string &entrySymbol,
                                                         uint32_t frameBytes)
{
    // extern "C" void trypillia_start(void) -- called from the boot code in 64-bit mode.
    // Reserves the shadow-stack frame region used by compiled code (the VM "slots"),
    // runs the top-level script, then calls the entry function. Never returns.
    BackendResult out;
    out.entrySymbol = "trypillia_start";
    Encoder enc;

    uint32_t frame = (frameBytes + 15u) & ~15u;
    enc.emitByte(0xFA); // cli
    // sub rsp, frame + 8   (entry rsp = 8 mod 16; leaves rsp 16-byte aligned for calls)
    enc.emitByte(0x48);
    enc.emitByte(0x81);
    enc.emitByte(0xEC);
    enc.emitU32(frame + 8u);

    auto callWithFrame = [&](const std::string &sym) {
        enc.emitByte(0x31); // xor edi, edi   (vm = null)
        enc.emitByte(0xFF);
        enc.emitByte(0x48); // mov rsi, rsp   (frame base)
        enc.emitByte(0x89);
        enc.emitByte(0xE6);
        enc.emitByte(0x31); // xor edx, edx   (argc = 0)
        enc.emitByte(0xD2);
        enc.callSymbol(sym);
    };
    callWithFrame(rootSymbol);
    callWithFrame(entrySymbol);

    enc.emitByte(0xFA); // .hang: cli
    enc.emitByte(0xF4); //        hlt
    enc.emitByte(0xEB); //        jmp .hang
    enc.emitByte(0xFC);

    out.code = enc.code();
    out.relocs = enc.relocs();
    out.ok = true;
    return out;
}

BackendResult X64ObjectBackend::compileMainStub(const std::string &entrySymbol, TargetAbi abi)
{
    const bool win64 = (abi == TargetAbi::Win64);
    BackendResult out;
    out.entrySymbol = "main";
    Encoder enc;

    enc.emitByte(0x41);
    enc.emitByte(0x54); // push r12
    enc.emitByte(0x41);
    enc.emitByte(0x55); // push r13
    if (win64)
    {
        enc.subRspI8(40); // 32B shadow space + 8B alignment
        enc.movRR(Reg::R12, Reg::RCX);
        enc.movRR(Reg::R13, Reg::RDX);
        enc.leaRipSymbol(Reg::RCX, entrySymbol);
        enc.callSymbol("trypillia_aot_set_entry_fn");
        enc.movRR(Reg::RCX, Reg::R12);
        enc.movRR(Reg::RDX, Reg::R13);
        enc.callSymbol("trypillia_aot_main");
        enc.addRspI8(40);
    }
    else
    {
        enc.subRspI8(8);
        enc.movRR(Reg::R12, Reg::RDI);
        enc.movRR(Reg::R13, Reg::RSI);
        enc.leaRipSymbol(Reg::RDI, entrySymbol);
        enc.callSymbol("trypillia_aot_set_entry_fn");
        enc.movRR(Reg::RDI, Reg::R12);
        enc.movRR(Reg::RSI, Reg::R13);
        enc.callSymbol("trypillia_aot_main");
        enc.addRspI8(8);
    }
    enc.emitByte(0x41);
    enc.emitByte(0x5D); // pop r13
    enc.emitByte(0x41);
    enc.emitByte(0x5C); // pop r12
    enc.ret();

    out.code = enc.code();
    out.relocs = enc.relocs();
    out.ok = true;
    return out;
}

} // namespace trypillia::aot::x64
