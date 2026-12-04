#ifndef TRYPILLIA_ARM64_ENCODER_H
#define TRYPILLIA_ARM64_ENCODER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../x64/Encoder.h"

namespace trypillia::aot::arm64
{

// =============================================================
// AArch64 (ARMv8-A, AAPCS64) instruction encoder.
//
// Fixed 32-bit little-endian instructions covering the exact
// subset needed by the Trypillia AOT IR backend.
// =============================================================

enum class Reg64 : uint8_t
{
    X0 = 0,
    X1 = 1,
    X2 = 2,
    X3 = 3,
    X4 = 4,
    X5 = 5,
    X6 = 6,
    X7 = 7,
    X8 = 8,
    X9 = 9,
    X10 = 10,
    X11 = 11,
    X12 = 12,
    X13 = 13,
    X14 = 14,
    X15 = 15,
    X16 = 16,
    X17 = 17,
    X18 = 18,
    X19 = 19,
    X20 = 20,
    X21 = 21,
    X22 = 22,
    X23 = 23,
    X24 = 24,
    X25 = 25,
    X26 = 26,
    X27 = 27,
    X28 = 28,
    X29 = 29, // FP
    X30 = 30, // LR
    SP = 31,  // SP or XZR depending on instruction
};

enum class VReg : uint8_t
{
    D0 = 0,
    D1 = 1,
    D2 = 2,
    D3 = 3,
    D4 = 4,
    D5 = 5,
    D6 = 6,
    D7 = 7,
    D16 = 16,
    D17 = 17,
};

enum class Cond : uint8_t
{
    EQ = 0x0, // Z == 1
    NE = 0x1, // Z == 0
    CS = 0x2, // C == 1 (HS)
    CC = 0x3, // C == 0 (LO)
    MI = 0x4, // N == 1 (FP <, false for NaN)
    PL = 0x5, // N == 0
    HI = 0x8, // C == 1 && Z == 0 (unsigned >)
    LS = 0x9, // C == 0 || Z == 1 (unsigned <=, FP <=, false for NaN)
    GE = 0xA, // N == V (signed >=, FP >=, false for NaN)
    LT = 0xB, // N != V (signed <)
    GT = 0xC, // Z == 0 && N == V (signed >, FP >, false for NaN)
    LE = 0xD, // Z == 1 || N != V (signed <=)
};

class Encoder
{
  public:
    struct PendingJump
    {
        size_t instrOffset; // byte offset of the 32-bit B / B.cond instruction
        bool isCond;        // true = B.cond (imm19), false = B (imm26)
        Cond cond;
    };

    const std::vector<uint8_t> &code() const { return buf_; }
    const std::vector<x64::Reloc> &relocs() const { return relocs_; }
    const std::vector<std::vector<PendingJump>> &pendingJumps() const { return pending_; }
    size_t currentOffset() const { return buf_.size(); }

    void emitU32(uint32_t insn);

    // Control / stack
    void nop();
    void brk(uint16_t imm = 0);
    void ret();
    void stpPre(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff);
    void stpOff(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff);
    void ldpPost(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff);
    void ldpOff(Reg64 rt1, Reg64 rt2, Reg64 base, int32_t byteOff);

    // GP moves and immediates
    void movRR(Reg64 dst, Reg64 src);
    void movSP(Reg64 dst, Reg64 src); // ADD dst, src, #0 (handles SP)
    void movz(Reg64 dst, uint16_t imm16, uint8_t shift16);
    void movk(Reg64 dst, uint16_t imm16, uint8_t shift16);
    void movRI64(Reg64 dst, uint64_t imm);
    void movRI32(Reg64 dst, int32_t imm);

    // GP arithmetic & bitwise
    void addRI(Reg64 dst, Reg64 src, uint32_t imm);
    void subRI(Reg64 dst, Reg64 src, uint32_t imm);
    void addRR(Reg64 dst, Reg64 src1, Reg64 src2);
    void subRR(Reg64 dst, Reg64 src1, Reg64 src2);
    void andRR(Reg64 dst, Reg64 src1, Reg64 src2);
    void orrRR(Reg64 dst, Reg64 src1, Reg64 src2);
    void eorRR(Reg64 dst, Reg64 src1, Reg64 src2);

    // 32-bit GP bitwise / shifts (for JS/Trypillia int32 bitwise semantics)
    void andRR32(Reg64 dst, Reg64 src1, Reg64 src2);
    void orrRR32(Reg64 dst, Reg64 src1, Reg64 src2);
    void eorRR32(Reg64 dst, Reg64 src1, Reg64 src2);
    void mvnR32(Reg64 dst, Reg64 src);
    void lslRR32(Reg64 dst, Reg64 src1, Reg64 src2);
    void asrRR32(Reg64 dst, Reg64 src1, Reg64 src2);

    // Compare & conditional set
    void cmpRR(Reg64 lhs, Reg64 rhs);
    void cmpRI(Reg64 lhs, uint16_t imm12);
    void cset(Reg64 dst, Cond cond);

    // 64-bit GP & FP memory loads/stores (byteOff must be >= 0 and multiple of 8)
    void ldr64(Reg64 dst, Reg64 base, int32_t byteOff);
    void str64(Reg64 src, Reg64 base, int32_t byteOff);
    void ldrD(VReg dst, Reg64 base, int32_t byteOff);
    void strD(VReg src, Reg64 base, int32_t byteOff);

    // FP arithmetic, moves & conversions (double)
    void faddD(VReg dst, VReg src1, VReg src2);
    void fsubD(VReg dst, VReg src1, VReg src2);
    void fmulD(VReg dst, VReg src1, VReg src2);
    void fdivD(VReg dst, VReg src1, VReg src2);
    void fcmpD(VReg lhs, VReg rhs);
    void fmovFromGP(VReg dst, Reg64 src);
    void fmovToGP(Reg64 dst, VReg src);
    void fcvtzs32(Reg64 dstW, VReg srcD);
    void scvtf32(VReg dstD, Reg64 srcW);

    // Symbol addressing & calls (relocated)
    void adrpAddSymbol(Reg64 dst, const std::string &symbol);
    void blSymbol(const std::string &symbol);

    // Branches to labels (patched in pass 2)
    void bLabel(int labelId);
    void bCondLabel(Cond cond, int labelId);
    void patchLabels(const std::vector<size_t> &labelOffsets);

  private:
    std::vector<uint8_t> buf_;
    std::vector<x64::Reloc> relocs_;
    std::vector<std::vector<PendingJump>> pending_;
};

} // namespace trypillia::aot::arm64

#endif // TRYPILLIA_ARM64_ENCODER_H
