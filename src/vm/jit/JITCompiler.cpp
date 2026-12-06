#include "JITCompiler.h"

#ifdef TRYPILLIA_EMBEDDED

JitFunc JITCompiler::compileMathFunction(ObjFunction *function)
{
    (void)function;
    return nullptr;
}

#else

#include <string>

#include "../aot/IRLowering.h"
#include "../aot/IROptimizer.h"
#include "SljitIRBackend.h"

JitFunc JITCompiler::compileMathFunction(ObjFunction *function)
{
    if (!function || !function->chunk)
        return nullptr;

    trypillia::aot::IRFunction ir;
    std::string error;
    if (!trypillia::aot::IRLowering::lower(function, ir, error))
        return nullptr;

    trypillia::aot::IROptimizer::optimize(ir);
    function->jitFrameSlots = ir.frameSlots;
    return trypillia::jit::SljitIRBackend::compile(ir);
}

#endif
