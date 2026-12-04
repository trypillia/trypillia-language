#ifndef TRYPILLIA_JIT_H
#define TRYPILLIA_JIT_H

#include "../compiler/Chunk.h"

// Native entry point of a JIT-compiled function:
//   double fn(void *vm, double *args, int argCount, double n)
typedef double (*JitFunc)(void *, double *, int, double);

// Compiles hot functions to native code in-process. It lowers bytecode with the
// same IRLowering + IROptimizer pipeline as `build --aot` and emits machine code
// through sljit, calling the same runtime helpers as AOT-compiled binaries.
class JITCompiler
{
  public:
    // Returns nullptr when the function uses a construct the shared IR pipeline
    // does not support (the VM then keeps interpreting it).
    JitFunc compileMathFunction(ObjFunction *function);
};

#endif // TRYPILLIA_JIT_H
