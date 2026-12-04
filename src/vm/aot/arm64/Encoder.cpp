#include "Encoder.h"

#include <cassert>

namespace trypillia::aot::arm64
{

static inline uint32_t r(Reg64 reg)
{
    return static_cast<uint32_t>(reg) & 31u;
}

static inline uint32_t v(VReg reg)
{
    return static_cast<uint32_t>(reg) & 31u;
}

void Encoder::emitU32(uint32_t insn)
{
    buf_.push_back(static_cast<uint8_t>(insn & 0xffu));
    buf_.push_back(static_cast<uint8_t>((insn >> 8) & 0xffu));
    buf_.push_back(static_cast<uint8_t>((insn >> 16) & 0xffu));
    buf_.push_back(static_cast<uint8_t>((insn >> 24) & 0xffu));
}

void Encoder::nop()
{
    emitU32(0xD503201Fu);
}

void Encoder::brk(uint16_t imm)
{
    emitU32(0xD4200000u | (static_cast<uint32_t>(imm) << 5));
}

void Encoder::ret()
{
    emitU32(0xD65F03C0u);
}

void Encoder::stpPre(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff)
{
    assert((byteOff % 8) == 0);
    int32_t imm7 = byteOff / 8;
    assert(imm7 >= -64 && imm7 <= 63);
    emitU32(0xA9800000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (r(rt2) << 10) | (r(base) << 5) | r(rt1));
}

void Encoder::stpOff(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff)
{
    assert((byteOff % 8) == 0);
    int32_t imm7 = byteOff / 8;
    assert(imm7 >= -64 && imm7 <= 63);
    emitU32(0xA9000000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (r(rt2) << 10) | (r(base) << 5) | r(rt1));
}

void Encoder::ldpPost(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff)
{
    assert((byteOff % 8) == 0);
    int32_t imm7 = byteOff / 8;
    assert(imm7 >= -64 && imm7 <= 63);
    emitU32(0xA8C00000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (r(rt2) << 10) | (r(base) << 5) | r(rt1));
}

void Encoder::ldpOff(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff)
{
    assert((byteOff % 8) == 0);
    int32_t imm7 = byteOff / 8;
    assert(imm7 >= -64 && imm7 <= 63);
    emitU32(0xA9400000u | ((static_cast<uint32_t>(imm7) & 0x7Fu) << 15) | (r(rt2) << 10) | (r(base) << 5) | r(rt1));
}

void Encoder::movRR(Reg64 dst, Reg64 src)
{
    // ORR Xd, XZR, Xm
    emitU32(0xAA0003E0u | (r(src) << 16) | r(dst));
}

void Encoder::movSP(Reg64 dst, Reg64 src)
{
    // ADD Xd, Xn, #0 (valid for SP)
    emitU32(0x91000000u | (r(src) << 5) | r(dst));
}

void Encoder::movz(Reg64 dst, uint16_t imm16, uint8_t shift16)
{
    assert(shift16 <= 3);
    emitU32(0xD2800000u | (static_cast<uint32_t>(shift16) << 21) | (static_cast<uint32_t>(imm16) << 5) | r(dst));
}

void Encoder::movk(Reg64 dst, uint16_t imm16, uint8_t shift16)
{
    assert(shift16 <= 3);
    emitU32(0xF2800000u | (static_cast<uint32_t>(shift16) << 21) | (static_cast<uint32_t>(imm16) << 5) | r(dst));
}

void Encoder::movRI64(Reg64 dst, uint64_t imm)
{
    bool first = true;
    for (uint8_t hw = 0; hw < 4; ++hw)
    {
        uint16_t chunk = static_cast<uint16_t>((imm >> (hw * 16)) & 0xFFFFu);
        if (chunk != 0)
        {
            if (first)
            {
                movz(dst, chunk, hw);
                first = false;
            }
            else
            {
                movk(dst, chunk, hw);
            }
        }
    }
    if (first)
    {
        movz(dst, 0, 0);
    }
}

void Encoder::movRI32(Reg64 dst, int32_t imm)
{
    movRI64(dst, static_cast<uint64_t>(static_cast<int64_t>(imm)));
}

void Encoder::addRI(Reg64 dst, Reg64 src, uint32_t imm)
{
    if (imm <= 0xFFFu)
    {
        emitU32(0x91000000u | ((imm & 0xFFFu) << 10) | (r(src) << 5) | r(dst));
    }
    else
    {
        movRI64(Reg64::X16, imm);
        addRR(dst, src, Reg64::X16);
    }
}

void Encoder::subRI(Reg64 dst, Reg64 src, uint32_t imm)
{
    if (imm <= 0xFFFu)
    {
        emitU32(0xD1000000u | ((imm & 0xFFFu) << 10) | (r(src) << 5) | r(dst));
    }
    else
    {
        movRI64(Reg64::X16, imm);
        subRR(dst, src, Reg64::X16);
    }
}

void Encoder::addRR(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0x8B000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::subRR(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0xCB000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::andRR(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0x8A000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::orrRR(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0xAA000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::eorRR(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0xCA000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::andRR32(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0x0A000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::orrRR32(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0x2A000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::eorRR32(Reg64 dst, Reg64 src1, Reg64 src2)
{
    emitU32(0x4A000000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::mvnR32(Reg64 dst, Reg64 src)
{
    // ORN Wd, WZR, Wm
    emitU32(0x2A2003E0u | (r(src) << 16) | r(dst));
}

void Encoder::lslRR32(Reg64 dst, Reg64 src1, Reg64 src2)
{
    // LSLV Wd, Wn, Wm
    emitU32(0x1AC02000u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::asrRR32(Reg64 dst, Reg64 src1, Reg64 src2)
{
    // ASRV Wd, Wn, Wm
    emitU32(0x1AC02800u | (r(src2) << 16) | (r(src1) << 5) | r(dst));
}

void Encoder::cmpRR(Reg64 lhs, Reg64 rhs)
{
    // SUBS XZR, Xn, Xm
    emitU32(0xEB00001Fu | (r(rhs) << 16) | (r(lhs) << 5));
}

void Encoder::cmpRI(Reg64 lhs, uint16_t imm12)
{
    assert(imm12 <= 0xFFFu);
    // SUBS XZR, Xn, #imm12
    emitU32(0xF100001Fu | ((static_cast<uint32_t>(imm12) & 0xFFFu) << 10) | (r(lhs) << 5));
}

void Encoder::cset(Reg64 dst, Cond cond)
{
    // CSINC Xd, XZR, XZR, invert(cond)
    uint32_t invCond = static_cast<uint32_t>(cond) ^ 1u;
    emitU32(0x9A9F07E0u | (invCond << 12) | r(dst));
}

void Encoder::ldr64(Reg64 dst, Reg64 base, int32_t byteOff)
{
    assert(byteOff >= 0 && (byteOff % 8) == 0);
    uint32_t uimm12 = static_cast<uint32_t>(byteOff / 8);
    if (uimm12 <= 0xFFFu)
    {
        emitU32(0xF9400000u | (uimm12 << 10) | (r(base) << 5) | r(dst));
    }
    else
    {
        movRI64(Reg64::X16, static_cast<uint64_t>(byteOff));
        addRR(Reg64::X16, base, Reg64::X16);
        emitU32(0xF9400000u | (r(Reg64::X16) << 5) | r(dst));
    }
}

void Encoder::str64(Reg64 src, Reg64 base, int32_t byteOff)
{
    assert(byteOff >= 0 && (byteOff % 8) == 0);
    uint32_t uimm12 = static_cast<uint32_t>(byteOff / 8);
    if (uimm12 <= 0xFFFu)
    {
        emitU32(0xF9000000u | (uimm12 << 10) | (r(base) << 5) | r(src));
    }
    else
    {
        movRI64(Reg64::X16, static_cast<uint64_t>(byteOff));
        addRR(Reg64::X16, base, Reg64::X16);
        emitU32(0xF9000000u | (r(Reg64::X16) << 5) | r(src));
    }
}

void Encoder::ldrD(VReg dst, Reg64 base, int32_t byteOff)
{
    assert(byteOff >= 0 && (byteOff % 8) == 0);
    uint32_t uimm12 = static_cast<uint32_t>(byteOff / 8);
    if (uimm12 <= 0xFFFu)
    {
        emitU32(0xFD400000u | (uimm12 << 10) | (r(base) << 5) | v(dst));
    }
    else
    {
        movRI64(Reg64::X16, static_cast<uint64_t>(byteOff));
        addRR(Reg64::X16, base, Reg64::X16);
        emitU32(0xFD400000u | (r(Reg64::X16) << 5) | v(dst));
    }
}

void Encoder::strD(VReg src, Reg64 base, int32_t byteOff)
{
    assert(byteOff >= 0 && (byteOff % 8) == 0);
    uint32_t uimm12 = static_cast<uint32_t>(byteOff / 8);
    if (uimm12 <= 0xFFFu)
    {
        emitU32(0xFD000000u | (uimm12 << 10) | (r(base) << 5) | v(src));
    }
    else
    {
        movRI64(Reg64::X16, static_cast<uint64_t>(byteOff));
        addRR(Reg64::X16, base, Reg64::X16);
        emitU32(0xFD000000u | (r(Reg64::X16) << 5) | v(src));
    }
}

void Encoder::faddD(VReg dst, VReg src1, VReg src2)
{
    emitU32(0x1E602800u | (v(src2) << 16) | (v(src1) << 5) | v(dst));
}

void Encoder::fsubD(VReg dst, VReg src1, VReg src2)
{
    emitU32(0x1E603800u | (v(src2) << 16) | (v(src1) << 5) | v(dst));
}

void Encoder::fmulD(VReg dst, VReg src1, VReg src2)
{
    emitU32(0x1E600800u | (v(src2) << 16) | (v(src1) << 5) | v(dst));
}

void Encoder::fdivD(VReg dst, VReg src1, VReg src2)
{
    emitU32(0x1E601800u | (v(src2) << 16) | (v(src1) << 5) | v(dst));
}

void Encoder::fcmpD(VReg lhs, VReg rhs)
{
    emitU32(0x1E602000u | (v(rhs) << 16) | (v(lhs) << 5));
}

void Encoder::fmovFromGP(VReg dst, Reg64 src)
{
    emitU32(0x9E670000u | (r(src) << 5) | v(dst));
}

void Encoder::fmovToGP(Reg64 dst, VReg src)
{
    emitU32(0x9E660000u | (v(src) << 5) | r(dst));
}

void Encoder::fcvtzs32(Reg64 dstW, VReg srcD)
{
    emitU32(0x1E780000u | (v(srcD) << 5) | r(dstW));
}

void Encoder::scvtf32(VReg dstD, Reg64 srcW)
{
    emitU32(0x1E620000u | (r(srcW) << 5) | v(dstD));
}

void Encoder::adrpAddSymbol(Reg64 dst, const std::string &symbol)
{
    size_t adrpOff = buf_.size();
    emitU32(0x90000000u | r(dst)); // ADRP Xd, symbol@PAGE
    relocs_.push_back(x64::Reloc{adrpOff, symbol, 0, x64::RelocKind::R_AARCH64_ADR_PREL_PG_HI21});

    size_t addOff = buf_.size();
    emitU32(0x91000000u | (r(dst) << 5) | r(dst)); // ADD Xd, Xd, symbol@PAGEOFF
    relocs_.push_back(x64::Reloc{addOff, symbol, 0, x64::RelocKind::R_AARCH64_ADD_ABS_LO12_NC});
}

void Encoder::blSymbol(const std::string &symbol)
{
    size_t off = buf_.size();
    emitU32(0x94000000u); // BL symbol
    relocs_.push_back(x64::Reloc{off, symbol, 0, x64::RelocKind::R_AARCH64_CALL26});
}

void Encoder::bLabel(int labelId)
{
    if (static_cast<size_t>(labelId) >= pending_.size())
        pending_.resize(static_cast<size_t>(labelId) + 1);
    pending_[static_cast<size_t>(labelId)].push_back(PendingJump{buf_.size(), false, Cond::EQ});
    emitU32(0x14000000u);
}

void Encoder::bCondLabel(Cond cond, int labelId)
{
    if (static_cast<size_t>(labelId) >= pending_.size())
        pending_.resize(static_cast<size_t>(labelId) + 1);
    pending_[static_cast<size_t>(labelId)].push_back(PendingJump{buf_.size(), true, cond});
    emitU32(0x54000000u | (static_cast<uint32_t>(cond) & 0xFu));
}

void Encoder::patchLabels(const std::vector<size_t> &labelOffsets)
{
    for (size_t lid = 0; lid < pending_.size(); ++lid)
    {
        if (pending_[lid].empty())
            continue;
        size_t target = labelOffsets[lid];
        for (const auto &pj : pending_[lid])
        {
            int64_t diffBytes = static_cast<int64_t>(target) - static_cast<int64_t>(pj.instrOffset);
            assert((diffBytes % 4) == 0);
            int64_t diffWords = diffBytes / 4;
            uint32_t insn = 0;
            if (pj.isCond)
            {
                assert(diffWords >= -(1 << 18) && diffWords < (1 << 18));
                insn = 0x54000000u | ((static_cast<uint32_t>(diffWords) & 0x7FFFFu) << 5) |
                       (static_cast<uint32_t>(pj.cond) & 0xFu);
            }
            else
            {
                assert(diffWords >= -(1 << 25) && diffWords < (1 << 25));
                insn = 0x14000000u | (static_cast<uint32_t>(diffWords) & 0x03FFFFFFu);
            }
            buf_[pj.instrOffset + 0] = static_cast<uint8_t>(insn & 0xffu);
            buf_[pj.instrOffset + 1] = static_cast<uint8_t>((insn >> 8) & 0xffu);
            buf_[pj.instrOffset + 2] = static_cast<uint8_t>((insn >> 16) & 0xffu);
            buf_[pj.instrOffset + 3] = static_cast<uint8_t>((insn >> 24) & 0xffu);
        }
    }
}

} // namespace trypillia::aot::arm64
