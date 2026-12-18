#ifndef TRYPILLIA_AOT_INTRINSICS_H
#define TRYPILLIA_AOT_INTRINSICS_H

#include <cstddef>
#include <cstdint>

// Freestanding (bare-metal) intrinsics.
//
// These look like ordinary global function calls in Trypillia source, but when
// compiled with `build --aot --freestanding` the AOT lowering turns each call
// into a handful of raw machine instructions (no runtime, no VM, no libc).
// They are registered as builtin symbols so the semantic analyzer accepts them;
// outside --freestanding they simply do not exist at runtime.
//
// Numbers in Trypillia are IEEE doubles, so addresses and values are exact up to
// 2^53. 64-bit memory access is therefore deliberately not offered yet.
namespace trypillia::aot
{

enum class Intrinsic : uint8_t
{
    MemRead8,
    MemRead16,
    MemRead32,
    MemWrite8,
    MemWrite16,
    MemWrite32,
    PortIn8,
    PortIn16,
    PortIn32,
    PortOut8,
    PortOut16,
    PortOut32,
    CpuCli,
    CpuSti,
    CpuHlt,
};

struct IntrinsicInfo
{
    const char *name;
    Intrinsic id;
    int arity;
    bool returnsValue;
};

inline constexpr IntrinsicInfo kIntrinsics[] = {
    {"mem_read_u8", Intrinsic::MemRead8, 1, true},    {"mem_read_u16", Intrinsic::MemRead16, 1, true},
    {"mem_read_u32", Intrinsic::MemRead32, 1, true},  {"mem_write_u8", Intrinsic::MemWrite8, 2, false},
    {"mem_write_u16", Intrinsic::MemWrite16, 2, false}, {"mem_write_u32", Intrinsic::MemWrite32, 2, false},
    {"port_in8", Intrinsic::PortIn8, 1, true},        {"port_in16", Intrinsic::PortIn16, 1, true},
    {"port_in32", Intrinsic::PortIn32, 1, true},      {"port_out8", Intrinsic::PortOut8, 2, false},
    {"port_out16", Intrinsic::PortOut16, 2, false},   {"port_out32", Intrinsic::PortOut32, 2, false},
    {"cpu_cli", Intrinsic::CpuCli, 0, false},         {"cpu_sti", Intrinsic::CpuSti, 0, false},
    {"cpu_hlt", Intrinsic::CpuHlt, 0, false},
};
inline constexpr size_t kIntrinsicCount = sizeof(kIntrinsics) / sizeof(kIntrinsics[0]);

inline const IntrinsicInfo *findIntrinsic(const char *name);
inline const IntrinsicInfo *findIntrinsic(Intrinsic id)
{
    for (size_t i = 0; i < kIntrinsicCount; ++i)
        if (kIntrinsics[i].id == id)
            return &kIntrinsics[i];
    return nullptr;
}

} // namespace trypillia::aot

#include <cstring>
namespace trypillia::aot
{
inline const IntrinsicInfo *findIntrinsic(const char *name)
{
    for (size_t i = 0; i < kIntrinsicCount; ++i)
        if (std::strcmp(kIntrinsics[i].name, name) == 0)
            return &kIntrinsics[i];
    return nullptr;
}
} // namespace trypillia::aot

#endif // TRYPILLIA_AOT_INTRINSICS_H
