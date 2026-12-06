#ifndef TRYPILLIA_ARM32_OBJECT_BACKEND_H
#define TRYPILLIA_ARM32_OBJECT_BACKEND_H

#include "../IR.h"
#include "../ObjectTypes.h"
#include "Encoder.h"

namespace trypillia::aot::arm32
{

// =============================================================
// Arm32ObjectBackend
//
// Translates the IR defined in IR.h into ARMv7-A hard-float (AAPCS)
// machine bytes plus ELF32 relocations and rodata entries.
//
// Entry convention (matches JitFunc):
//   R0 = vm_ptr, R1 = args_ptr, R2 = argCount, D0 = n / return value.
//
// Callee-saved registers used:
//   R4 = saved args_ptr, R5 = saved vm_ptr.
// =============================================================

class Arm32ObjectBackend
{
  public:
    static BackendResult compile(const IRFunction &ir);
    static BackendResult compileMainStub(const std::string &entrySymbol);
};

} // namespace trypillia::aot::arm32

#endif // TRYPILLIA_ARM32_OBJECT_BACKEND_H
