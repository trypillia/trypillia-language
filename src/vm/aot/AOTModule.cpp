#include "AOTModule.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <unordered_map>
#include <vector>

#include "../compiler/Chunk.h"
#include "AOTTrampoline.h"
#include "IRLowering.h"
#include "IROptimizer.h"
#include "Linker.h"
#include "arm64/Arm64ObjectBackend.h"
#include "object/CoffWriter.h"
#include "object/ElfWriter.h"
#include "object/MachOWriter.h"
#include "x64/X64ObjectBackend.h"

namespace trypillia::aot
{

bool AOTModule::compileToExecutable(ObjFunction *root, const std::string &outPath, const Options &opt,
                                    std::string &outError)
{
    if (!root)
    {
        outError = "null root function";
        return false;
    }

    // Discover the entry script and every reachable user function (fn / non-capturing lambda).
    std::vector<ObjFunction *> funcs;
    std::unordered_map<ObjFunction *, std::string> funcSymbols;
    if (!IRLowering::collectReachableFunctions(root, funcs, funcSymbols, outError))
    {
        return false;
    }

    std::vector<x64::BackendResult> compiled;
    compiled.reserve(funcs.size());
    std::set<std::string> definedSymbols;

    for (ObjFunction *fn : funcs)
    {
        IRFunction ir;
        if (!IRLowering::lower(fn, ir, outError, &funcSymbols, funcSymbols[fn]))
        {
            return false;
        }
        IROptimizer::optimize(ir);

#if defined(__aarch64__) || defined(_M_ARM64)
        auto be = arm64::Arm64ObjectBackend::compile(ir);
#else
        auto be = x64::X64ObjectBackend::compile(ir);
#endif
        if (!be.ok)
        {
            outError = "backend failed for '" + fn->name + "': " + be.error;
            return false;
        }

        definedSymbols.insert(be.entrySymbol);
        for (const auto &rod : be.rodata)
        {
            definedSymbols.insert(rod.symbol);
        }
        compiled.push_back(std::move(be));
    }

    // Collect external undefined symbols referenced by relocations across all functions.
    std::set<std::string> undef;
    for (const auto &be : compiled)
    {
        for (const auto &r : be.relocs)
        {
            if (!definedSymbols.count(r.symbol))
            {
                undef.insert(r.symbol);
            }
        }
    }
    std::vector<object::Symbol> undefList;
    for (const auto &name : undef)
    {
        object::Symbol s;
        s.name = name;
        s.definedHere = false;
        s.isLocal = false;
        undefList.push_back(s);
    }

    // Set up scratch dir for intermediate files.
    std::string scratch = opt.scratchDir;
    if (scratch.empty())
    {
        scratch = std::filesystem::temp_directory_path().string() + "/trypillia_aot";
    }
    std::error_code ec;
    std::filesystem::create_directories(scratch, ec);
    if (ec)
    {
        outError = "could not create scratch dir: " + scratch + ": " + ec.message();
        return false;
    }

#if defined(_WIN32)
    std::string objPath = scratch + "/aot.obj";
    std::string trampolineC = scratch + "/trampoline.c";
    std::string trampolineO = scratch + "/trampoline.obj";
#else
    std::string objPath = scratch + "/aot.o";
    std::string trampolineC = scratch + "/trampoline.c";
    std::string trampolineO = scratch + "/trampoline.o";
#endif

    // Write the multi-function AOT object file
#if defined(_WIN32)
    if (!object::CoffWriter::write(objPath, compiled, undefList, outError))
    {
        return false;
    }
#elif defined(__APPLE__)
    if (!object::MachOWriter::write(objPath, compiled, undefList, outError))
    {
        return false;
    }
#else
    if (!object::ElfWriter::write(objPath, compiled, undefList, outError))
    {
        return false;
    }
#endif

    // Write the C trampoline (constructor that calls
    // trypillia_aot_set_entry_fn(&entry))
    if (!writeEntryTrampolineC(trampolineC, compiled[0].entrySymbol, outError))
    {
        return false;
    }

    // Compile the trampoline C -> object file using the system C compiler.
    {
#if defined(_WIN32)
        std::string cmd = "cl /nologo /c /Fo\"" + trampolineO + "\" \"" + trampolineC + "\" 2>&1";
#elif defined(__APPLE__)
#if defined(__aarch64__)
        std::string cmd = "cc -arch arm64 -c -o '" + trampolineO + "' '" + trampolineC + "' 2>&1";
#else
        std::string cmd = "cc -arch x86_64 -c -o '" + trampolineO + "' '" + trampolineC + "' 2>&1";
#endif
#else
        std::string cmd = "cc -c -o '" + trampolineO + "' '" + trampolineC + "' 2>&1";
#endif
        int rc = std::system(cmd.c_str());
        if (rc != 0)
        {
            outError = "compiling trampoline C failed: " + cmd;
            return false;
        }
    }

    // Link everything into the final executable.
    std::vector<std::string> objects = {objPath, trampolineO};
    return Linker::link(outPath, objects, opt.rtLibPath, opt.ccArgs, outError);
}

} // namespace trypillia::aot
