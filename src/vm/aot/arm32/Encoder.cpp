#include "Encoder.h"

namespace trypillia::aot::arm32
{

static inline uint32_t r(Reg32 reg)
{
    return static_cast<uint32_t>(reg);
}

static inline uint32_t d(VReg reg)
{
    return static_cast<uint32_t>(reg);
}

void Encoder::emitU32(uint32_t insn)
{
    buf_.push_back(static_cast<uint8_t>(insn & 0xffu));
    buf_.push_back(static_cast<uint8_t>((insn >> 8) & 0xffu));
    buf_.push_back(static_cast<uint8_t>((insn >> 16) & 0xffu));
    buf_.push_back(static_cast<uint8_t>((insn >> 24) & 0xffu));
}

void Encoder::patchU32(size_t offset, uint32_t insn)
{
    buf_[offset + 0] = static_cast<uint8_t>(insn & 0xffu);
    buf_[offset + 1] = static_cast<uint8_t>((insn >> 8) & 0xffu);
    buf_[offset + 2] = static_cast<uint8_t>((insn >> 16) & 0xffu);
    buf_[offset + 3] = static_cast<uint8_t>((insn >> 24) & 0xffu);
}

void Encoder::push(uint16_t regMask)
{
    emitU32(0xE92D0000u | static_cast<uint32_t>(regMask));
}

void Encoder::pop(uint16_t regMask)
{
    emitU32(0xE8BD0000u | static_cast<uint32_t>(regMask));
}

void Encoder::bx(Reg32 rm)
{
    emitU32(0xE12FFF10u | r(rm));
}

void Encoder::udf()
{
    emitU32(0xE7F000F0u);
}

void Encoder::movw(Reg32 rd, uint16_t imm16, Cond cond)
{
    uint32_t c = static_cast<uint32_t>(cond);
    emitU32((c << 28) | 0x03000000u | (((static_cast<uint32_t>(imm16) >> 12) & 0xFu) << 16) | (r(rd) << 12) |
            (static_cast<uint32_t>(imm16) & 0xFFFu));
}

void Encoder::movt(Reg32 rd, uint16_t imm16, Cond cond)
{
    uint32_t c = static_cast<uint32_t>(cond);
    emitU32((c << 28) | 0x03400000u | (((static_cast<uint32_t>(imm16) >> 12) & 0xFu) << 16) | (r(rd) << 12) |
            (static_cast<uint32_t>(imm16) & 0xFFFu));
}

void Encoder::movRI32(Reg32 rd, uint32_t imm)
{
    movw(rd, static_cast<uint16_t>(imm & 0xFFFFu));
    uint16_t hi = static_cast<uint16_t>((imm >> 16) & 0xFFFFu);
    if (hi != 0)
        movt(rd, hi);
}

void Encoder::movRR(Reg32 rd, Reg32 rm)
{
    emitU32(0xE1A00000u | (r(rd) << 12) | r(rm));
}

void Encoder::cset(Reg32 rd, Cond cond)
{
    movw(rd, 0);
    movw(rd, 1, cond);
}

void Encoder::addRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE0800000u | (r(rn) << 16) | (r(rd) << 12) | r(rm));
}

void Encoder::subRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE0400000u | (r(rn) << 16) | (r(rd) << 12) | r(rm));
}

void Encoder::addRI(Reg32 rd, Reg32 rn, uint32_t imm)
{
    if (imm <= 255u)
    {
        emitU32(0xE2800000u | (r(rn) << 16) | (r(rd) << 12) | imm);
    }
    else
    {
        movRI32(Reg32::IP, imm);
        addRR(rd, rn, Reg32::IP);
    }
}

void Encoder::subRI(Reg32 rd, Reg32 rn, uint32_t imm)
{
    if (imm <= 255u)
    {
        emitU32(0xE2400000u | (r(rn) << 16) | (r(rd) << 12) | imm);
    }
    else
    {
        movRI32(Reg32::IP, imm);
        subRR(rd, rn, Reg32::IP);
    }
}

void Encoder::andRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE0000000u | (r(rn) << 16) | (r(rd) << 12) | r(rm));
}

void Encoder::andRI8(Reg32 rd, Reg32 rn, uint8_t imm8)
{
    emitU32(0xE2000000u | (r(rn) << 16) | (r(rd) << 12) | static_cast<uint32_t>(imm8));
}

void Encoder::orrRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE1800000u | (r(rn) << 16) | (r(rd) << 12) | r(rm));
}

void Encoder::orrsRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE1900000u | (r(rn) << 16) | (r(rd) << 12) | r(rm));
}

void Encoder::eorRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE0200000u | (r(rn) << 16) | (r(rd) << 12) | r(rm));
}

void Encoder::mvnR(Reg32 rd, Reg32 rm)
{
    emitU32(0xE1E00000u | (r(rd) << 12) | r(rm));
}

void Encoder::lslRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE1A00010u | (r(rd) << 12) | (r(rm) << 8) | r(rn));
}

void Encoder::asrRR(Reg32 rd, Reg32 rn, Reg32 rm)
{
    emitU32(0xE1A00050u | (r(rd) << 12) | (r(rm) << 8) | r(rn));
}

void Encoder::lsrRI(Reg32 rd, Reg32 rm, uint8_t shift)
{
    emitU32(0xE1A00020u | (r(rd) << 12) | (static_cast<uint32_t>(shift & 31u) << 7) | r(rm));
}

void Encoder::cmpRR(Reg32 rn, Reg32 rm)
{
    emitU32(0xE1500000u | (r(rn) << 16) | r(rm));
}

void Encoder::ldr32(Reg32 rt, Reg32 rn, int32_t off)
{
    if (off >= -4095 && off <= 4095)
    {
        uint32_t u = (off >= 0) ? (1u << 23) : 0u;
        uint32_t absOff = static_cast<uint32_t>(off >= 0 ? off : -off);
        emitU32(0xE5100000u | u | (r(rn) << 16) | (r(rt) << 12) | absOff);
    }
    else
    {
        movRI32(Reg32::IP, static_cast<uint32_t>(off));
        addRR(Reg32::IP, rn, Reg32::IP);
        ldr32(rt, Reg32::IP, 0);
    }
}

void Encoder::str32(Reg32 rt, Reg32 rn, int32_t off)
{
    if (off >= -4095 && off <= 4095)
    {
        uint32_t u = (off >= 0) ? (1u << 23) : 0u;
        uint32_t absOff = static_cast<uint32_t>(off >= 0 ? off : -off);
        emitU32(0xE5000000u | u | (r(rn) << 16) | (r(rt) << 12) | absOff);
    }
    else
    {
        movRI32(Reg32::IP, static_cast<uint32_t>(off));
        addRR(Reg32::IP, rn, Reg32::IP);
        str32(rt, Reg32::IP, 0);
    }
}

void Encoder::ldrD(VReg dd, Reg32 rn, int32_t off)
{
    if (off >= 0 && off <= 1020 && (off & 3) == 0)
    {
        emitU32(0xED900B00u | (r(rn) << 16) | (d(dd) << 12) | static_cast<uint32_t>(off >> 2));
    }
    else
    {
        movRI32(Reg32::IP, static_cast<uint32_t>(off));
        addRR(Reg32::IP, rn, Reg32::IP);
        ldrD(dd, Reg32::IP, 0);
    }
}

void Encoder::strD(VReg dd, Reg32 rn, int32_t off)
{
    if (off >= 0 && off <= 1020 && (off & 3) == 0)
    {
        emitU32(0xED800B00u | (r(rn) << 16) | (d(dd) << 12) | static_cast<uint32_t>(off >> 2));
    }
    else
    {
        movRI32(Reg32::IP, static_cast<uint32_t>(off));
        addRR(Reg32::IP, rn, Reg32::IP);
        strD(dd, Reg32::IP, 0);
    }
}

void Encoder::faddD(VReg dd, VReg dn, VReg dm)
{
    emitU32(0xEE300B00u | (d(dn) << 16) | (d(dd) << 12) | d(dm));
}

void Encoder::fsubD(VReg dd, VReg dn, VReg dm)
{
    emitU32(0xEE300B40u | (d(dn) << 16) | (d(dd) << 12) | d(dm));
}

void Encoder::fmulD(VReg dd, VReg dn, VReg dm)
{
    emitU32(0xEE200B00u | (d(dn) << 16) | (d(dd) << 12) | d(dm));
}

void Encoder::fdivD(VReg dd, VReg dn, VReg dm)
{
    emitU32(0xEE800B00u | (d(dn) << 16) | (d(dd) << 12) | d(dm));
}

void Encoder::fcmpD(VReg dd, VReg dm)
{
    emitU32(0xEEB40B40u | (d(dd) << 12) | d(dm)); // vcmp.f64
    emitU32(0xEEF1FA10u);                          // vmrs APSR_nzcv, fpscr
}

void Encoder::vcvtS32FromF64(VReg dstSingleAlias, VReg dm)
{
    emitU32(0xEEBD0BC0u | ((d(dstSingleAlias) & 15u) << 12) | d(dm));
}

void Encoder::vmovGPFromS(Reg32 rt, VReg srcSingleAlias)
{
    emitU32(0xEE100A10u | ((d(srcSingleAlias) & 15u) << 16) | (r(rt) << 12));
}

void Encoder::vmovSFromGP(VReg dstSingleAlias, Reg32 rt)
{
    emitU32(0xEE000A10u | ((d(dstSingleAlias) & 15u) << 16) | (r(rt) << 12));
}

void Encoder::vcvtF64FromS32(VReg dd, VReg srcSingleAlias)
{
    emitU32(0xEEB80BC0u | (d(dd) << 12) | (d(srcSingleAlias) & 15u));
}

void Encoder::vmovDFromGP(VReg dm, Reg32 rtLo, Reg32 rtHi)
{
    emitU32(0xEC400B10u | (r(rtHi) << 16) | (r(rtLo) << 12) | d(dm));
}

void Encoder::loadSymbolAddr(Reg32 rd, const std::string &sym)
{
    // PC at add rd, rd, pc is (this_movw_off + 16), so MOVW gets (sym - (. + 16))
    // and MOVT gets (sym - (. + 12)), encoding initial addends -16 (0xFFF0) and -12 (0xFFF4).
    relocs_.push_back({currentOffset(), sym, 0, RelocKind::R_ARM_MOVW_PREL_NC});
    movw(rd, 0xFFF0u);
    relocs_.push_back({currentOffset(), sym, 0, RelocKind::R_ARM_MOVT_PREL});
    movt(rd, 0xFFF4u);
    addRR(rd, rd, Reg32::PC);
}

void Encoder::blSymbol(const std::string &sym)
{
    relocs_.push_back({currentOffset(), sym, 0, RelocKind::R_ARM_CALL});
    emitU32(0xEBFFFFFEu); // bl 0 (implicit addend -8)
}

void Encoder::bLabel(int label)
{
    bCondLabel(Cond::AL, label);
}

void Encoder::bCondLabel(Cond cond, int label)
{
    if (label < 0)
        return;
    size_t idx = static_cast<size_t>(label);
    if (pending_.size() <= idx)
        pending_.resize(idx + 1);
    pending_[idx].push_back({currentOffset(), cond});
    emitU32((static_cast<uint32_t>(cond) << 28) | 0x0A000000u);
}

void Encoder::patchLabels(const std::vector<size_t> &labelOffsets)
{
    for (size_t lid = 0; lid < pending_.size(); ++lid)
    {
        if (pending_[lid].empty() || lid >= labelOffsets.size())
            continue;
        size_t target = labelOffsets[lid];
        for (const auto &j : pending_[lid])
        {
            int32_t diff = static_cast<int32_t>(target) - static_cast<int32_t>(j.instrOffset + 8);
            uint32_t imm24 = static_cast<uint32_t>(diff >> 2) & 0x00FFFFFFu;
            uint32_t word = (static_cast<uint32_t>(j.cond) << 28) | 0x0A000000u | imm24;
            patchU32(j.instrOffset, word);
        }
    }
}

} // namespace trypillia::aot::arm32
