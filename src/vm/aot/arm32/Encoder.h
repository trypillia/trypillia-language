#ifndef TRYPILLIA_ARM32_ENCODER_H
#define TRYPILLIA_ARM32_ENCODER_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../ObjectTypes.h"

namespace trypillia::aot::arm32
{

// =============================================================
// ARM32 (ARMv5TE / ARMv6 / ARMv7-A, LE/BE) instruction encoder.
//
// Fixed 32-bit ARM instructions covering the exact subset needed by
// the Trypillia AOT IR backend across hard-float, softfp, and soft-float.
// =============================================================

enum class Reg32 : uint8_t
{
    R0 = 0,
    R1 = 1,
    R2 = 2,
    R3 = 3,
    R4 = 4,
    R5 = 5,
    R6 = 6,
    R7 = 7,
    R8 = 8,
    R9 = 9,
    R10 = 10,
    R11 = 11,
    R12 = 12,
    IP = 12,
    SP = 13,
    LR = 14,
    PC = 15,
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
};

enum class Cond : uint8_t
{
    EQ = 0x0, // Z == 1
    NE = 0x1, // Z == 0
    CS = 0x2, // C == 1 (HS)
    CC = 0x3, // C == 0 (LO)
    MI = 0x4, // N == 1 (FP <, false for NaN)
    PL = 0x5, // N == 0
    VS = 0x6, // V == 1
    VC = 0x7, // V == 0
    HI = 0x8, // C == 1 && Z == 0
    LS = 0x9, // C == 0 || Z == 1 (FP <=, false for NaN)
    GE = 0xA, // N == V (FP >=, false for NaN)
    LT = 0xB, // N != V
    GT = 0xC, // Z == 0 && N == V (FP >, false for NaN)
    LE = 0xD, // Z == 1 || N != V
    AL = 0xE, // Always
};

class Encoder
{
  public:
    struct PendingJump
    {
        size_t instrOffset; // byte offset of 32-bit B / B<cond> instruction
        Cond cond;
    };

    struct PoolEntry
    {
        size_t ldrOffset; // offset of LDR rd, [pc, #disp]
        Reg32 rd;
        bool isSymbol;
        uint32_t immVal;
        std::string sym;
        size_t addOffset; // offset of ADD rd, rd, pc (for symbol PC-rel)
    };

    explicit Encoder(Arm32Target target = kDefaultArm32Target) : target_(target) {}

    const Arm32Target &target() const { return target_; }
    const std::vector<uint8_t> &code() const { return buf_; }
    const std::vector<Reloc> &relocs() const { return relocs_; }
    const std::vector<std::vector<PendingJump>> &pendingJumps() const { return pending_; }
    size_t currentOffset() const { return buf_.size(); }

    // --- Stack frame / flow ---
    void push(uint16_t regMask);
    void pop(uint16_t regMask);
    void bx(Reg32 rm);
    void udf();

    // --- Moves & 32-bit constants ---
    void movw(Reg32 rd, uint16_t imm16, Cond cond = Cond::AL);
    void movt(Reg32 rd, uint16_t imm16, Cond cond = Cond::AL);
    void movRI32(Reg32 rd, uint32_t imm);
    void movRR(Reg32 rd, Reg32 rm);
    void cset(Reg32 rd, Cond cond);

    // --- GP Arithmetic / Bitwise ---
    void addRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void subRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void addRI(Reg32 rd, Reg32 rn, uint32_t imm);
    void subRI(Reg32 rd, Reg32 rn, uint32_t imm);
    void andRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void andRI8(Reg32 rd, Reg32 rn, uint8_t imm8);
    void orrRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void orrsRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void eorRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void mvnR(Reg32 rd, Reg32 rm);
    void lslRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void asrRR(Reg32 rd, Reg32 rn, Reg32 rm);
    void lsrRI(Reg32 rd, Reg32 rm, uint8_t shift);
    void cmpRR(Reg32 rn, Reg32 rm);
    void cmpRI8(Reg32 rn, uint8_t imm8);

    // --- GP & VFP memory ---
    void ldr32(Reg32 rt, Reg32 rn, int32_t off = 0);
    void str32(Reg32 rt, Reg32 rn, int32_t off = 0);
    void ldrD(VReg dd, Reg32 rn, int32_t off = 0);
    void strD(VReg dd, Reg32 rn, int32_t off = 0);

    // --- VFP double-precision arithmetic & conversions ---
    void faddD(VReg dd, VReg dn, VReg dm);
    void fsubD(VReg dd, VReg dn, VReg dm);
    void fmulD(VReg dd, VReg dn, VReg dm);
    void fdivD(VReg dd, VReg dn, VReg dm);
    void fcmpD(VReg dd, VReg dm);

    // Uses even single register S(2 * dIdx), which aliases low half of VReg(dIdx).
    void vcvtS32FromF64(VReg dstSingleAlias, VReg dm);
    void vmovGPFromS(Reg32 rt, VReg srcSingleAlias);
    void vmovSFromGP(VReg dstSingleAlias, Reg32 rt);
    void vcvtF64FromS32(VReg dd, VReg srcSingleAlias);
    void vmovDFromGP(VReg dm, Reg32 rtLo, Reg32 rtHi);

    // --- Literal pools & Relocatable symbol address / call / branch ---
    void loadSymbolAddr(Reg32 rd, const std::string &sym);
    void flushPool(bool emitSkipBranch);
    void flushPoolIfNeeded();
    void blSymbol(const std::string &sym);
    void bLabel(int label);
    void bCondLabel(Cond cond, int label);
    void patchLabels(const std::vector<size_t> &labelOffsets);

  private:
    Arm32Target target_;
    std::vector<uint8_t> buf_;
    std::vector<Reloc> relocs_;
    std::vector<std::vector<PendingJump>> pending_;
    std::vector<PoolEntry> pool_;

    void emitU32(uint32_t insn);
    void patchU32(size_t offset, uint32_t insn);
};

} // namespace trypillia::aot::arm32

#endif // TRYPILLIA_ARM32_ENCODER_H
