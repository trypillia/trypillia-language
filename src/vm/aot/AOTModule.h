#ifndef TRYPILLIA_AOT_MODULE_H
#define TRYPILLIA_AOT_MODULE_H

#include <string>

#include "../compiler/Chunk.h"

namespace trypillia::aot
{

// AOTModule — Phase-1 entry point.
//
// Walks an ObjFunction tree, lowers each function to IR, asks the
// x64 backend for code+relocs, writes a single .o file, generates
// a tiny C trampoline for entry-point installation, compiles it
// with the system `cc`, and links the final executable with
// libtrypillia_rt.
//
// Returns true on success. On failure, `outError` describes why
// (typically "this construct is not supported in Phase 1 AOT,
// fallback to interpreter"). The caller (BuildCommand) should
// then fall back to the legacy Serializer-based build.
class AOTModule
{
  public:
    struct Options
    {
        // Path to libtrypillia_rt (the static library that
        // contains jit_*_helper + AOTMain). The Linker will pass
        // -L<dir> -ltrypillia_rt.
        std::string rtLibPath;

        // Extra args appended to the cc command line (e.g. user
        // -L... -l...).
        std::vector<std::string> ccArgs;

        // Directory in which to drop intermediate files (.o, .c).
        // Defaults to a tempdir.
        std::string scratchDir;
    };

    // Options for compileToObject (no linking, no host runtime).
    struct ObjectOptions
    {
        // Bare-metal output: no VM, no libc, no runtime library. Only a restricted,
        // statically-resolvable subset of the language is accepted (numbers, booleans,
        // locals, control flow, top-level `fn` declarations called by name, and the
        // intrinsics from Intrinsics.h).
        bool freestanding = false;

        // Top-level function that the generated `trypillia_start` calls (freestanding).
        std::string entryFunction = "kmain";

        // Size of the slot frame reserved on the stack by `trypillia_start`.
        // All call frames of the program live inside it, so it bounds recursion depth.
        uint32_t frameBytes = 64 * 1024;
    };

    // Compile to a relocatable object file only (ELF64 on Linux). With
    // `opt.freestanding` the object references no libc/VM symbols except the small set
    // documented in runtime/freestanding/README.md, which the boot code must provide.
    static bool compileToObject(ObjFunction *root, const std::string &outPath, const ObjectOptions &opt,
                                std::string &outError);

    static bool compileToExecutable(ObjFunction *root, const std::string &outPath, const Options &opt,
                                    std::string &outError);
};

} // namespace trypillia::aot

#endif // TRYPILLIA_AOT_MODULE_H
