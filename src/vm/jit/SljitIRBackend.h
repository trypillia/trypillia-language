#ifndef TRYPILLIA_SLJIT_IR_BACKEND_H
#define TRYPILLIA_SLJIT_IR_BACKEND_H

#include "../aot/IR.h"
#include "JITCompiler.h"

namespace trypillia::jit
{

// Translates a Trypillia IRFunction into in-memory executable native code via
// sljit, sharing IRLowering, IROptimizer and the runtime helpers with AOT.
class SljitIRBackend
{
  public:
    // Returns nullptr if the IR contains an op this backend does not support.
    static JitFunc compile(const aot::IRFunction &ir);
};

} // namespace trypillia::jit

#endif // TRYPILLIA_SLJIT_IR_BACKEND_H
