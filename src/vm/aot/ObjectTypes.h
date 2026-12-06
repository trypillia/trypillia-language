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

} // namespace trypillia::aot

#endif // TRYPILLIA_AOT_OBJECT_TYPES_H
