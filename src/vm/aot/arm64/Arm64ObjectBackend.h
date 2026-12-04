#ifndef TRYPILLIA_ARM64_OBJECT_BACKEND_H
#define TRYPILLIA_ARM64_OBJECT_BACKEND_H

#include "../IR.h"
#include "../x64/X64ObjectBackend.h"
#include "Encoder.h"

namespace trypillia::aot::arm64
{

// =============================================================
// Arm64ObjectBackend
//
// Translates the IR defined in IR.h into AArch64 (ARMv8-A, AAPCS64)
// machine bytes plus relocations and rodata entries.
//
// Uses the same AAPCS64 calling convention across Linux ARM64,
// macOS Apple Silicon, Android ARM64, and Windows ARM64:
//   X0 = vm_ptr, X1 = args_ptr, W2 = argCount, D0 = n / return value.
//
// Callee-saved registers used:
//   X19 = saved args_ptr, X20 = saved vm_ptr.
// =============================================================

class Arm64ObjectBackend
{
  public:
    static x64::BackendResult compile(const IRFunction &ir);
    static x64::BackendResult compileMainStub(const std::string &entrySymbol);
};

} // namespace trypillia::aot::arm64

#endif // TRYPILLIA_ARM64_OBJECT_BACKEND_H
