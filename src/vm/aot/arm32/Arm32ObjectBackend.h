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
// Translates the IR defined in IR.h into ARM32 (ARMv5TE / ARMv6 / ARMv7-A,
// hard-float / softfp / soft-float, LE / BE) machine bytes plus ELF32
// relocations and rodata entries.
//
// Entry convention (matches JitFunc):
//   hard-float: R0 = vm_ptr, R1 = args_ptr, R2 = argCount, D0 = n / ret double
//   soft/softfp: R0 = vm_ptr, R1 = args_ptr, R2 = argCount, [SP,#0..7] = n,
//                ret double in (R0, R1).
//
// Callee-saved registers used:
//   R4 = saved args_ptr, R5 = saved vm_ptr, R6 = scratch across calls.
// =============================================================

class Arm32ObjectBackend
{
  public:
    static BackendResult compile(const IRFunction &ir, Arm32Target target = kDefaultArm32Target);
    static BackendResult compileMainStub(const std::string &entrySymbol, Arm32Target target = kDefaultArm32Target);
};

} // namespace trypillia::aot::arm32

#endif // TRYPILLIA_ARM32_OBJECT_BACKEND_H
