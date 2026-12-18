#include "IROptimizer.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace trypillia::aot
{

static uint64_t doubleToBits(double d)
{
    uint64_t bits = 0;
    std::memcpy(&bits, &d, sizeof(double));
    return bits;
}

static double bitsToDouble(uint64_t bits)
{
    double d = 0.0;
    std::memcpy(&d, &bits, sizeof(double));
    return d;
}

static bool isRawNumber(uint64_t bits)
{
    return (bits & QNAN) != QNAN;
}

static bool fitsInt32(double d)
{
    return std::isfinite(d) && d >= -2147483648.0 && d <= 2147483647.0;
}

void IROptimizer::optimize(IRFunction &ir)
{
    if (ir.code.empty())
        return;

    // Collect instruction indices that are branch targets (basic block starts).
    std::unordered_set<size_t> blockStarts;
    for (int target : ir.labelTargetInstr)
    {
        if (target >= 0)
            blockStarts.insert(static_cast<size_t>(target));
    }

    // Also collect slots whose address is taken via StoreAddr (conservative).
    std::unordered_set<int> addressTaken;
    for (const auto &ins : ir.code)
    {
        if (ins.op == IROp::StoreAddr)
            addressTaken.insert(ins.src1);
    }

    // Local constant table: slot -> raw 64-bit NaN-boxed value (only tracked for
    // pure numbers so type-error panic paths are preserved).
    std::unordered_map<int, uint64_t> knownNum;

    auto killSlot = [&](int slot) { knownNum.erase(slot); };

    auto setConstNum = [&](IRInstr &ins, uint64_t bits) {
        ins.op = IROp::ConstNum;
        ins.src1 = -1;
        ins.src2 = -1;
        ins.src3 = -1;
        ins.immD = bitsToDouble(bits);
        if (isRawNumber(bits) && !addressTaken.count(ins.dst))
            knownNum[ins.dst] = bits;
        else
            killSlot(ins.dst);
    };

    for (size_t i = 0; i < ir.code.size(); ++i)
    {
        if (blockStarts.count(i))
            knownNum.clear();

        IRInstr &ins = ir.code[i];
        switch (ins.op)
        {
        case IROp::Nop:
        case IROp::LoadLocal:
        case IROp::LoadArg:
            break;

        case IROp::ConstNum: {
            uint64_t bits = doubleToBits(ins.immD);
            if (isRawNumber(bits) && !addressTaken.count(ins.dst))
                knownNum[ins.dst] = bits;
            else
                killSlot(ins.dst);
            break;
        }

        case IROp::Move:
        case IROp::StoreLocal: {
            if (ins.dst == ins.src1)
            {
                ins.op = IROp::Nop;
                break;
            }
            auto it = knownNum.find(ins.src1);
            if (it != knownNum.end() && !addressTaken.count(ins.dst))
                knownNum[ins.dst] = it->second;
            else
                killSlot(ins.dst);
            break;
        }
        case IROp::StoreArg: {
            if (ins.slot == ins.src1)
            {
                ins.op = IROp::Nop;
                break;
            }
            auto it = knownNum.find(ins.src1);
            if (it != knownNum.end() && !addressTaken.count(ins.slot))
                knownNum[ins.slot] = it->second;
            else
                killSlot(ins.slot);
            break;
        }

        case IROp::Add:
        case IROp::Sub:
        case IROp::Mul:
        case IROp::Div:
        case IROp::Mod: {
            auto it1 = knownNum.find(ins.src1);
            auto it2 = knownNum.find(ins.src2);
            if (it1 != knownNum.end() && it2 != knownNum.end())
            {
                double a = bitsToDouble(it1->second);
                double b = bitsToDouble(it2->second);
                double r = 0.0;
                if (ins.op == IROp::Add)
                    r = a + b;
                else if (ins.op == IROp::Sub)
                    r = a - b;
                else if (ins.op == IROp::Mul)
                    r = a * b;
                else if (ins.op == IROp::Div)
                    r = a / b;
                else
                    r = std::fmod(a, b);
                uint64_t rbits = doubleToBits(r);
                if (isRawNumber(rbits))
                {
                    setConstNum(ins, rbits);
                    break;
                }
            }
            killSlot(ins.dst);
            break;
        }

        case IROp::And:
        case IROp::Or:
        case IROp::Xor:
        case IROp::Shl:
        case IROp::Shr: {
            auto it1 = knownNum.find(ins.src1);
            auto it2 = knownNum.find(ins.src2);
            if (it1 != knownNum.end() && it2 != knownNum.end())
            {
                double a = bitsToDouble(it1->second);
                double b = bitsToDouble(it2->second);
                if (fitsInt32(a) && fitsInt32(b))
                {
                    int32_t ia = static_cast<int32_t>(a);
                    int32_t ib = static_cast<int32_t>(b);
                    int32_t res = 0;
                    if (ins.op == IROp::And)
                        res = ia & ib;
                    else if (ins.op == IROp::Or)
                        res = ia | ib;
                    else if (ins.op == IROp::Xor)
                        res = ia ^ ib;
                    else if (ins.op == IROp::Shl)
                        res = static_cast<int32_t>(static_cast<uint32_t>(ia) << (ib & 31));
                    else
                        res = ia >> (ib & 31);
                    setConstNum(ins, doubleToBits(static_cast<double>(res)));
                    break;
                }
            }
            killSlot(ins.dst);
            break;
        }

        case IROp::Neg: {
            auto it = knownNum.find(ins.src1);
            if (it != knownNum.end())
            {
                setConstNum(ins, it->second ^ SIGN_BIT);
                break;
            }
            killSlot(ins.dst);
            break;
        }
        case IROp::BitNot: {
            auto it = knownNum.find(ins.src1);
            if (it != knownNum.end())
            {
                double a = bitsToDouble(it->second);
                if (fitsInt32(a))
                {
                    int32_t res = ~static_cast<int32_t>(a);
                    setConstNum(ins, doubleToBits(static_cast<double>(res)));
                    break;
                }
            }
            killSlot(ins.dst);
            break;
        }

        case IROp::CmpLt:
        case IROp::CmpLe:
        case IROp::CmpGt:
        case IROp::CmpGe:
        case IROp::CmpEq:
        case IROp::CmpNe: {
            auto it1 = knownNum.find(ins.src1);
            auto it2 = knownNum.find(ins.src2);
            if (it1 != knownNum.end() && it2 != knownNum.end())
            {
                double a = bitsToDouble(it1->second);
                double b = bitsToDouble(it2->second);
                bool res = false;
                if (ins.op == IROp::CmpLt)
                    res = (a < b);
                else if (ins.op == IROp::CmpLe)
                    res = (a <= b);
                else if (ins.op == IROp::CmpGt)
                    res = (a > b);
                else if (ins.op == IROp::CmpGe)
                    res = (a >= b);
                else if (ins.op == IROp::CmpEq)
                    res = (a == b);
                else
                    res = (a != b);
                setConstNum(ins, QNAN | (res ? TAG_TRUE : TAG_FALSE));
                break;
            }
            killSlot(ins.dst);
            break;
        }

        case IROp::Jump: {
            if (ins.src1 >= 0 && static_cast<size_t>(ins.src1) < ir.labelTargetInstr.size() &&
                ir.labelTargetInstr[static_cast<size_t>(ins.src1)] == static_cast<int>(i + 1))
            {
                ins.op = IROp::Nop;
            }
            knownNum.clear();
            break;
        }

        case IROp::JumpIfFalse:
        case IROp::JumpIfTrue:
        case IROp::Return:
        case IROp::RecursiveBaseCase:
        case IROp::CallRuntime:
        case IROp::CallRuntimeVoid:
        case IROp::CallDirect:
        case IROp::CallNative:
        case IROp::Intrinsic:
        case IROp::MakeClosure:
        case IROp::SetUpvalue:
        case IROp::CloseUpvalue:
        case IROp::StoreAddr:
            // Any control-flow transfer or call can mutate captured locals / slots.
            knownNum.clear();
            break;

        default:
            if (ins.dst >= 0)
                killSlot(ins.dst);
            break;
        }
    }

    // ---- Pass 2: Compact out Nop instructions and remap label targets ----
    std::vector<int> oldToNew(ir.code.size() + 1, 0);
    std::vector<IRInstr> compacted;
    compacted.reserve(ir.code.size());
    for (size_t i = 0; i < ir.code.size(); ++i)
    {
        oldToNew[i] = static_cast<int>(compacted.size());
        if (ir.code[i].op != IROp::Nop)
            compacted.push_back(std::move(ir.code[i]));
    }
    oldToNew[ir.code.size()] = static_cast<int>(compacted.size());

    for (int &target : ir.labelTargetInstr)
    {
        if (target >= 0 && static_cast<size_t>(target) < oldToNew.size())
            target = oldToNew[static_cast<size_t>(target)];
    }

    ir.code = std::move(compacted);
}

} // namespace trypillia::aot
