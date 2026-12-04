#include "Arm64ObjectBackend.h"

#include <cstring>
#include <unordered_map>

namespace trypillia::aot::arm64
{

using Reg = Reg64;

static int32_t slotOff(int slot)
{
    return slot * 8;
}

x64::BackendResult Arm64ObjectBackend::compile(const IRFunction &ir)
{
    x64::BackendResult out;
    out.entrySymbol = ir.name;
    Encoder enc;

    // ---- Prologue (32-byte 16-byte-aligned stack frame) ----
    // stp x29, x30, [sp, #-32]!
    // mov x29, sp
    // stp x19, x20, [sp, #16]
    // mov x19, x1   (args_ptr)
    // mov x20, x0   (vm_ptr)
    enc.stpPre(Reg::X29, Reg::X30, Reg::SP, -32);
    enc.movSP(Reg::X29, Reg::SP);
    enc.stpOff(Reg::X19, Reg::X20, Reg::SP, 16);
    enc.movRR(Reg::X19, Reg::X1);
    enc.movRR(Reg::X20, Reg::X0);

    auto emitEpilogue = [&]() {
        enc.ldpOff(Reg::X19, Reg::X20, Reg::SP, 16);
        enc.ldpPost(Reg::X29, Reg::X30, Reg::SP, 32);
        enc.ret();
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

    auto loadRaw = [&](Reg r, int slot) { enc.ldr64(r, Reg::X19, slotOff(slot)); };
    auto storeRaw = [&](int slot, Reg r) { enc.str64(r, Reg::X19, slotOff(slot)); };

    // Jump to `label` if the raw NaN-boxed value in `r` is NOT a number
    // (all QNAN bits set). Clobbers X11 and X12.
    auto jumpIfNotNumber = [&](Reg r, int label) {
        enc.movRI64(Reg::X11, QNAN);
        enc.andRR(Reg::X12, r, Reg::X11);
        enc.cmpRR(Reg::X12, Reg::X11);
        enc.bCondLabel(Cond::EQ, label);
    };

    // X9 = 0/1 -> NaN-boxed false/true, stored to `slot`.
    auto storeBoxedBool = [&](int slot) {
        enc.movRI64(Reg::X10, QNAN | TAG_FALSE);
        enc.addRR(Reg::X9, Reg::X9, Reg::X10);
        storeRaw(slot, Reg::X9);
    };

    // Sets flags for "is falsy" (nil -> 0, false -> 1): Cond::LS is falsy, Cond::HI is truthy.
    auto computeFalsy = [&](int slot) {
        loadRaw(Reg::X9, slot);
        enc.movRI64(Reg::X10, QNAN | TAG_NIL);
        enc.subRR(Reg::X9, Reg::X9, Reg::X10);
        enc.cmpRI(Reg::X9, 1);
    };

    auto rodataAddr = [&](Reg dst, const std::string &name) {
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
            x64::RodataEntry e;
            e.symbol = ir.name + "_str_" + std::to_string(rod.size());
            e.data.assign(name.begin(), name.end());
            e.data.push_back(0);
            rod.push_back(e);
            sym = e.symbol;
        }
        enc.adrpAddSymbol(dst, sym);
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
            enc.addRI(Reg::X9, Reg::X19, static_cast<uint32_t>(slotOff(ins.src1)));
            storeRaw(ins.dst, Reg::X9);
            break;
        }

        case IROp::MakeClosure: {
            // aot_make_closure_with_upvalues_helper(vm, fn_ptr, name, meta, frame_args, upval_desc)
            uint64_t upvalCount = ins.upvalDesc.size() / 2;
            uint64_t accessMod = static_cast<uint64_t>(ins.slot >= 0 ? (ins.slot & 0xFF) : 0);
            uint64_t meta = (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(ins.immI)))) |
                            (static_cast<uint64_t>(static_cast<uint16_t>(static_cast<int16_t>(ins.argc))) << 16) |
                            ((upvalCount & 0xFFFFu) << 32) | (accessMod << 48);
            enc.movRR(Reg::X0, Reg::X20);
            enc.adrpAddSymbol(Reg::X1, ins.symbol);
            rodataAddr(Reg::X2, ins.strArg);
            enc.movRI64(Reg::X3, meta);
            enc.movRR(Reg::X4, Reg::X19);
            if (upvalCount > 0)
                rodataAddr(Reg::X5, ins.upvalDesc);
            else
                enc.movRI32(Reg::X5, 0);
            enc.blSymbol("aot_make_closure_with_upvalues_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::GetUpvalue: {
            enc.movRR(Reg::X0, Reg::X20);
            enc.movRI32(Reg::X1, ins.slot);
            enc.blSymbol("aot_get_upvalue_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::SetUpvalue: {
            enc.movRR(Reg::X0, Reg::X20);
            enc.movRI32(Reg::X1, ins.slot);
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.blSymbol("aot_set_upvalue_helper");
            break;
        }
        case IROp::CloseUpvalue: {
            enc.movRR(Reg::X0, Reg::X19);
            enc.movRI32(Reg::X1, ins.slot);
            enc.blSymbol("aot_close_upvalues_helper");
            break;
        }
        case IROp::BuildList:
        case IROp::BuildMap: {
            enc.addRI(Reg::X0, Reg::X19, static_cast<uint32_t>(slotOff(ins.src1)));
            enc.movRI32(Reg::X1, ins.argc);
            enc.blSymbol(ins.op == IROp::BuildList ? "aot_build_list_helper" : "aot_build_map_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::IndexGet:
        case IROp::IterHasNext: {
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            enc.blSymbol(ins.op == IROp::IndexGet ? "aot_index_get_helper" : "aot_iter_has_next_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::IndexSet: {
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            enc.ldrD(VReg::D2, Reg::X19, slotOff(ins.src3));
            enc.blSymbol("aot_index_set_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::CreateClass: {
            rodataAddr(Reg::X0, ins.strArg);
            enc.movRI32(Reg::X1, ins.immI);
            enc.blSymbol("aot_create_class_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::Inherit:
        case IROp::Mixin: {
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            enc.blSymbol(ins.op == IROp::Inherit ? "aot_inherit_helper" : "aot_mixin_helper");
            break;
        }
        case IROp::FieldModifier: {
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            rodataAddr(Reg::X0, ins.strArg);
            enc.movRI32(Reg::X1, ins.immI);
            enc.blSymbol("aot_field_modifier_helper");
            break;
        }
        case IROp::BindMethod: {
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            rodataAddr(Reg::X0, ins.strArg);
            enc.movRI32(Reg::X1, ins.immI);
            enc.blSymbol("aot_bind_method_helper");
            break;
        }
        case IROp::PropertyGet: {
            enc.movRR(Reg::X0, Reg::X20);
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            rodataAddr(Reg::X1, ins.strArg);
            enc.blSymbol("aot_property_get_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::PropertySet: {
            enc.movRR(Reg::X0, Reg::X20);
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            rodataAddr(Reg::X1, ins.strArg);
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            enc.blSymbol("aot_property_set_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::GetSuper: {
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            rodataAddr(Reg::X0, ins.strArg);
            enc.blSymbol("aot_get_super_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }

        case IROp::ConstNum: {
            uint64_t bits;
            std::memcpy(&bits, &ins.immD, sizeof(double));
            enc.movRI64(Reg::X9, bits);
            storeRaw(ins.dst, Reg::X9);
            break;
        }
        case IROp::ConstStr: {
            enc.movRR(Reg::X0, Reg::X20);
            rodataAddr(Reg::X1, ins.strArg);
            enc.movRI32(Reg::X2, static_cast<int32_t>(ins.strArg.size()));
            enc.blSymbol("aot_make_string_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }

        case IROp::Move:
        case IROp::StoreLocal:
        case IROp::StoreArg: {
            int dstOff = (ins.op == IROp::StoreArg) ? slotOff(ins.slot) : slotOff(ins.dst);
            enc.ldr64(Reg::X9, Reg::X19, slotOff(ins.src1));
            enc.str64(Reg::X9, Reg::X19, dstOff);
            break;
        }
        case IROp::LoadLocal:
        case IROp::LoadArg:
            break;

        case IROp::Add: {
            int slow = newLabel();
            int done = newLabel();
            loadRaw(Reg::X9, ins.src1);
            loadRaw(Reg::X10, ins.src2);
            jumpIfNotNumber(Reg::X9, slow);
            jumpIfNotNumber(Reg::X10, slow);
            enc.ldrD(VReg::D4, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg::X19, slotOff(ins.src2));
            enc.faddD(VReg::D4, VReg::D4, VReg::D5);
            enc.strD(VReg::D4, Reg::X19, slotOff(ins.dst));
            enc.bLabel(done);
            bindHere(slow);
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            enc.blSymbol("aot_add_slow_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            bindHere(done);
            break;
        }
        case IROp::Sub:
        case IROp::Mul:
        case IROp::Div: {
            int err = errLabel(0);
            loadRaw(Reg::X9, ins.src1);
            loadRaw(Reg::X10, ins.src2);
            jumpIfNotNumber(Reg::X9, err);
            jumpIfNotNumber(Reg::X10, err);
            enc.ldrD(VReg::D4, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg::X19, slotOff(ins.src2));
            if (ins.op == IROp::Sub)
                enc.fsubD(VReg::D4, VReg::D4, VReg::D5);
            else if (ins.op == IROp::Mul)
                enc.fmulD(VReg::D4, VReg::D4, VReg::D5);
            else
                enc.fdivD(VReg::D4, VReg::D4, VReg::D5);
            enc.strD(VReg::D4, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::Mod: {
            int err = errLabel(0);
            loadRaw(Reg::X9, ins.src1);
            loadRaw(Reg::X10, ins.src2);
            jumpIfNotNumber(Reg::X9, err);
            jumpIfNotNumber(Reg::X10, err);
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            enc.blSymbol("jit_mod_helper");
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }

        case IROp::And:
        case IROp::Or:
        case IROp::Xor:
        case IROp::Shl:
        case IROp::Shr: {
            int err = errLabel(0);
            loadRaw(Reg::X9, ins.src1);
            loadRaw(Reg::X10, ins.src2);
            jumpIfNotNumber(Reg::X9, err);
            jumpIfNotNumber(Reg::X10, err);
            enc.ldrD(VReg::D4, Reg::X19, slotOff(ins.src1));
            enc.fcvtzs32(Reg::X9, VReg::D4);
            enc.ldrD(VReg::D5, Reg::X19, slotOff(ins.src2));
            enc.fcvtzs32(Reg::X10, VReg::D5);
            switch (ins.op)
            {
            case IROp::And:
                enc.andRR32(Reg::X9, Reg::X9, Reg::X10);
                break;
            case IROp::Or:
                enc.orrRR32(Reg::X9, Reg::X9, Reg::X10);
                break;
            case IROp::Xor:
                enc.eorRR32(Reg::X9, Reg::X9, Reg::X10);
                break;
            case IROp::Shl:
                enc.lslRR32(Reg::X9, Reg::X9, Reg::X10);
                break;
            default:
                enc.asrRR32(Reg::X9, Reg::X9, Reg::X10);
                break;
            }
            enc.scvtf32(VReg::D4, Reg::X9);
            enc.strD(VReg::D4, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::BitNot: {
            int err = errLabel(1);
            loadRaw(Reg::X9, ins.src1);
            jumpIfNotNumber(Reg::X9, err);
            enc.ldrD(VReg::D4, Reg::X19, slotOff(ins.src1));
            enc.fcvtzs32(Reg::X9, VReg::D4);
            enc.mvnR32(Reg::X9, Reg::X9);
            enc.scvtf32(VReg::D4, Reg::X9);
            enc.strD(VReg::D4, Reg::X19, slotOff(ins.dst));
            break;
        }
        case IROp::Not: {
            computeFalsy(ins.src1);
            enc.cset(Reg::X9, Cond::LS);
            storeBoxedBool(ins.dst);
            break;
        }
        case IROp::Neg: {
            int err = errLabel(1);
            loadRaw(Reg::X9, ins.src1);
            jumpIfNotNumber(Reg::X9, err);
            enc.movRI64(Reg::X10, SIGN_BIT);
            enc.eorRR(Reg::X9, Reg::X9, Reg::X10);
            storeRaw(ins.dst, Reg::X9);
            break;
        }

        case IROp::CmpLt:
        case IROp::CmpLe:
        case IROp::CmpGt:
        case IROp::CmpGe: {
            int err = errLabel(0);
            loadRaw(Reg::X9, ins.src1);
            loadRaw(Reg::X10, ins.src2);
            jumpIfNotNumber(Reg::X9, err);
            jumpIfNotNumber(Reg::X10, err);
            enc.ldrD(VReg::D4, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg::X19, slotOff(ins.src2));
            enc.fcmpD(VReg::D4, VReg::D5);
            Cond c = Cond::MI;
            if (ins.op == IROp::CmpLe)
                c = Cond::LS;
            else if (ins.op == IROp::CmpGt)
                c = Cond::GT;
            else if (ins.op == IROp::CmpGe)
                c = Cond::GE;
            enc.cset(Reg::X9, c);
            storeBoxedBool(ins.dst);
            break;
        }
        case IROp::CmpEq:
        case IROp::CmpNe: {
            int slow = newLabel();
            int merge = newLabel();
            loadRaw(Reg::X9, ins.src1);
            loadRaw(Reg::X10, ins.src2);
            jumpIfNotNumber(Reg::X9, slow);
            jumpIfNotNumber(Reg::X10, slow);
            enc.ldrD(VReg::D4, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D5, Reg::X19, slotOff(ins.src2));
            enc.fcmpD(VReg::D4, VReg::D5);
            enc.cset(Reg::X9, Cond::EQ); // false for NaN on ARM64
            enc.bLabel(merge);
            bindHere(slow);
            enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            enc.ldrD(VReg::D1, Reg::X19, slotOff(ins.src2));
            enc.blSymbol("aot_values_equal_helper");
            enc.andRR32(Reg::X9, Reg::X0, Reg::X0); // zero-extend W0 -> X9
            bindHere(merge);
            if (ins.op == IROp::CmpNe)
            {
                enc.movRI32(Reg::X10, 1);
                enc.eorRR(Reg::X9, Reg::X9, Reg::X10);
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
            enc.bCondLabel(Cond::LS, ins.src2);
            break;
        }
        case IROp::JumpIfTrue: {
            computeFalsy(ins.src1);
            enc.bCondLabel(Cond::HI, ins.src2);
            break;
        }

        case IROp::CallRuntime: {
            const std::string &sym = ins.symbol;
            if (sym == "aot_call_helper")
            {
                enc.movRR(Reg::X0, Reg::X20);
                enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
                enc.addRI(Reg::X1, Reg::X19, static_cast<uint32_t>(slotOff(ins.src1)));
                enc.movRI32(Reg::X2, ins.argc);
                enc.blSymbol(sym);
                enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            }
            else if (sym == "aot_get_global_helper")
            {
                enc.movRR(Reg::X0, Reg::X20);
                rodataAddr(Reg::X1, ins.strArg);
                enc.blSymbol(sym);
                enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            }
            else
            {
                out.ok = false;
                out.error = "unsupported runtime helper in AOT ARM64 backend: " + sym;
                return out;
            }
            break;
        }
        case IROp::CallRuntimeVoid: {
            const std::string &sym = ins.symbol;
            if (sym == "jit_set_global_helper" || sym == "aot_set_global_helper")
            {
                enc.movRR(Reg::X0, Reg::X20);
                rodataAddr(Reg::X1, ins.strArg);
                enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
                enc.blSymbol(sym);
            }
            else
            {
                out.ok = false;
                out.error = "unsupported runtime helper in AOT ARM64 backend: " + sym;
                return out;
            }
            break;
        }
        case IROp::CallDirect: {
            enc.movRR(Reg::X0, Reg::X20);
            enc.movRR(Reg::X1, Reg::X19);
            enc.movRI32(Reg::X2, ins.argc);
            if (ins.argc > 0)
            {
                enc.ldrD(VReg::D0, Reg::X19, slotOff(1));
            }
            else
            {
                enc.movz(Reg::X9, 0, 0);
                enc.fmovFromGP(VReg::D0, Reg::X9);
            }
            enc.blSymbol(ins.symbol);
            enc.strD(VReg::D0, Reg::X19, slotOff(ins.dst));
            break;
        }

        case IROp::Return: {
            if (ins.src1 >= 0)
            {
                enc.ldrD(VReg::D0, Reg::X19, slotOff(ins.src1));
            }
            else
            {
                enc.movz(Reg::X9, 0, 0);
                enc.fmovFromGP(VReg::D0, Reg::X9);
            }
            emitEpilogue();
            break;
        }

        case IROp::RecursiveBaseCase: {
            enc.ldrD(VReg::D4, Reg::X19, slotOff(ins.src1));
            uint64_t bits;
            std::memcpy(&bits, &ins.immD, sizeof(double));
            enc.movRI64(Reg::X9, bits);
            storeRaw(ins.dst, Reg::X9);
            enc.fmovFromGP(VReg::D5, Reg::X9);
            enc.fcmpD(VReg::D4, VReg::D5);
            enc.bCondLabel(Cond::MI, ins.endLabel);
            enc.strD(VReg::D4, Reg::X19, slotOff(ins.dst));
            enc.bLabel(ins.endLabel);
            break;
        }

        default:
            out.ok = false;
            out.error = "unsupported IR op in AOT ARM64 backend";
            return out;
        }
    }

    for (size_t lid = 0; lid < ir.labelTargetInstr.size(); ++lid)
    {
        if (ir.labelTargetInstr[lid] == static_cast<int>(ir.code.size()))
            labelToOffset[static_cast<int>(lid)] = enc.currentOffset();
    }

    // Default return 0.0
    enc.movz(Reg::X9, 0, 0);
    enc.fmovFromGP(VReg::D0, Reg::X9);
    emitEpilogue();

    // Out-of-line runtime error stubs
    for (auto &stub : errStubs)
    {
        bindHere(stub.label);
        enc.movRI32(Reg::X0, stub.kind);
        enc.blSymbol("aot_type_error_helper");
        enc.brk(0);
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

x64::BackendResult Arm64ObjectBackend::compileMainStub(const std::string &entrySymbol)
{
    x64::BackendResult out;
    out.entrySymbol = "main";
    Encoder enc;

    enc.stpPre(Reg::X29, Reg::X30, Reg::SP, -32);
    enc.movSP(Reg::X29, Reg::SP);
    enc.stpOff(Reg::X19, Reg::X20, Reg::SP, 16);
    enc.movRR(Reg::X19, Reg::X0); // save argc
    enc.movRR(Reg::X20, Reg::X1); // save argv

    enc.adrpAddSymbol(Reg::X0, entrySymbol);
    enc.blSymbol("trypillia_aot_set_entry_fn");

    enc.movRR(Reg::X0, Reg::X19); // restore argc
    enc.movRR(Reg::X1, Reg::X20); // restore argv
    enc.blSymbol("trypillia_aot_main");

    enc.ldpOff(Reg::X19, Reg::X20, Reg::SP, 16);
    enc.ldpPost(Reg::X29, Reg::X30, Reg::SP, 32);
    enc.ret();

    out.code = enc.code();
    out.relocs = enc.relocs();
    out.ok = true;
    return out;
}

} // namespace trypillia::aot::arm64
