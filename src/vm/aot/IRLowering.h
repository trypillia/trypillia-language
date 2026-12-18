#ifndef TRYPILLIA_IR_LOWERING_H
#define TRYPILLIA_IR_LOWERING_H

#include <string>
#include <unordered_map>
#include <vector>

#include "../compiler/Chunk.h"
#include "IR.h"
#include "Intrinsics.h"

namespace trypillia::aot
{

// Lowers an ObjFunction's Chunk to a typed linear IR. This
// is the AOT equivalent of the analysis pass inside
// JITCompiler::compileMathFunction. The lowering is *backend
// independent* — it produces IR that any CodeSink (x64-object)
// can consume.
// Information needed to lower code for bare-metal (--freestanding) targets,
// where there is no VM and therefore no global table or dynamic dispatch.
// Top-level `fn name(...)` declarations are resolved at compile time and
// called directly; intrinsics become raw instructions.
struct FreestandingInfo
{
    struct Fn
    {
        std::string symbol;
        int arity = 0;
        int maxArity = 0;
    };
    // global function name -> native symbol / arity
    std::unordered_map<std::string, Fn> fnByGlobal;
};

class IRLowering
{
  public:
    // Scan the root script for top-level `fn` declarations (OP_CLOSURE directly
    // followed by OP_DEFINE_GLOBAL) that capture nothing, and record them.
    static bool buildFreestandingInfo(ObjFunction *root,
                                      const std::unordered_map<ObjFunction *, std::string> &funcSymbols,
                                      FreestandingInfo &out, std::string &outError);

    // Discover all functions transitively referenced via OP_CLOSURE starting
    // from `root` and assign each a unique mangled native symbol name.
    // Rejects closures that capture upvalues (upvalueCount > 0).
    static bool collectReachableFunctions(ObjFunction *root, std::vector<ObjFunction *> &outFuncs,
                                          std::unordered_map<ObjFunction *, std::string> &outSymbols,
                                          std::string &outError);

    // Returns true on success; on failure (a Chunk construct we
    // don't yet support), returns false and `outError` is set.
    static bool lower(ObjFunction *function, IRFunction &out, std::string &outError,
                      const std::unordered_map<ObjFunction *, std::string> *funcSymbols = nullptr,
                      const std::string &overrideSymbol = "", const FreestandingInfo *fs = nullptr);
};

} // namespace trypillia::aot

#endif // TRYPILLIA_IR_LOWERING_H
