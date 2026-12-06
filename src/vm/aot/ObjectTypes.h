#ifndef TRYPILLIA_AOT_OBJECT_TYPES_H
#define TRYPILLIA_AOT_OBJECT_TYPES_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace trypillia::aot
{

// Architecture-neutral relocation kinds shared across backends and object writers.
// Numeric values match ELF64 relocation IDs so ElfWriter can emit them directly;
// MachOWriter and CoffWriter translate them to platform-specific relocation codes.
enum class RelocKind : uint32_t
{
    // x86-64 relocations
    R_X86_64_64 = 1,
    R_X86_64_PC32 = 2,

    // AArch64 relocations
    R_AARCH64_ABS64 = 257,
    R_AARCH64_ADR_PREL_PG_HI21 = 275,
    R_AARCH64_ADD_ABS_LO12_NC = 277,
    R_AARCH64_CALL26 = 283,

    // ARM32 relocations (ELF32 SHT_REL)
    R_ARM_REL32 = 3,
    R_ARM_CALL = 28,
    R_ARM_MOVW_PREL_NC = 45,
    R_ARM_MOVT_PREL = 46,
};

struct Reloc
{
    size_t offset;      // byte offset within the encoded code buffer
    std::string symbol; // symbol name to resolve against
    int64_t addend;     // constant added to the resolved symbol value
    RelocKind kind;
};

struct RodataEntry
{
    std::string symbol;        // local symbol name (e.g. "fn_str_0")
    std::vector<uint8_t> data; // raw bytes (e.g. NUL-terminated string)
};

struct BackendResult
{
    std::vector<uint8_t> code;
    std::vector<Reloc> relocs;
    std::vector<RodataEntry> rodata;
    std::string entrySymbol; // public symbol for this function
    bool ok = false;
    std::string error;
};

enum class TargetArch
{
    X86_64,
    AArch64,
    Arm32,
};

#if defined(__aarch64__) || defined(_M_ARM64)
static constexpr TargetArch kDefaultTargetArch = TargetArch::AArch64;
#elif defined(__arm__) || defined(_M_ARM)
static constexpr TargetArch kDefaultTargetArch = TargetArch::Arm32;
#else
static constexpr TargetArch kDefaultTargetArch = TargetArch::X86_64;
#endif

struct Arm32Target
{
    bool hasMovwMovt = true;  // ARMv7+ (MOVW/MOVT) vs ARMv5TE/ARMv6 (literal pools)
    bool hasVfp = true;       // Hardware VFP (vadd.f64, etc.) vs soft-float (__aeabi_d*)
    bool hardFloatAbi = true; // AAPCS hard-float (d0..d7) vs soft/softfp (r0..r3/stack)
    bool bigEndian = false;   // ELFDATA2LSB vs ELFDATA2MSB (armeb)
    uint8_t cpuArchTag = 10;  // 10=v7, 6=v6, 4=v5TE
    uint8_t fpArchTag = 4;    // 4=VFPv3-D16, 2=VFPv2, 0=none
};

static constexpr Arm32Target makeDefaultArm32Target()
{
    Arm32Target t{};
#if defined(__arm__) || defined(_M_ARM)
#if defined(__ARM_ARCH) && (__ARM_ARCH >= 7 || defined(__ARM_ARCH_6T2__))
    t.hasMovwMovt = true;
    t.cpuArchTag = 10;
#elif defined(__ARM_ARCH) && (__ARM_ARCH >= 6)
    t.hasMovwMovt = false;
    t.cpuArchTag = 6;
#else
    t.hasMovwMovt = false;
    t.cpuArchTag = 4;
#endif
#if defined(__ARM_FP) && ((__ARM_FP & 8) != 0)
    t.hasVfp = true;
    t.fpArchTag = (t.cpuArchTag >= 10) ? 4 : 2;
#else
    t.hasVfp = false;
    t.fpArchTag = 0;
#endif
#if defined(__ARM_PCS_VFP)
    t.hardFloatAbi = true;
#else
    t.hardFloatAbi = false;
#endif
#if defined(__BYTE_ORDER__) && (__BYTE_ORDER__ == __ORDER_BIG_ENDIAN__)
    t.bigEndian = true;
#else
    t.bigEndian = false;
#endif
#endif
    return t;
}

static constexpr Arm32Target kDefaultArm32Target = makeDefaultArm32Target();

} // namespace trypillia::aot

#endif // TRYPILLIA_AOT_OBJECT_TYPES_H
