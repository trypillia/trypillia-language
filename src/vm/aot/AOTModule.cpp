#include "AOTModule.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <set>
#include <unordered_map>
#include <vector>

#include "../compiler/Chunk.h"
#include "IRLowering.h"
#include "IROptimizer.h"
#include "Linker.h"
#include "arm32/Arm32ObjectBackend.h"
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
#elif defined(__arm__) || defined(_M_ARM)
        auto be = arm32::Arm32ObjectBackend::compile(ir);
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

    // Emit native `main(int argc, char **argv)` stub directly into the AOT object
    // (eliminates generating trampoline.c and invoking a separate C compiler).
    {
#if defined(__aarch64__) || defined(_M_ARM64)
        auto mainBe = arm64::Arm64ObjectBackend::compileMainStub(compiled[0].entrySymbol);
#elif defined(__arm__) || defined(_M_ARM)
        auto mainBe = arm32::Arm32ObjectBackend::compileMainStub(compiled[0].entrySymbol);
#else
        auto mainBe = x64::X64ObjectBackend::compileMainStub(compiled[0].entrySymbol);
#endif
        definedSymbols.insert(mainBe.entrySymbol);
        compiled.push_back(std::move(mainBe));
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
#else
    std::string objPath = scratch + "/aot.o";
#endif

    // Write the multi-function AOT object file (including native `main` stub)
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

    // Link everything into the final executable.
    std::vector<std::string> objects = {objPath};
    return Linker::link(outPath, objects, opt.rtLibPath, opt.ccArgs, outError);
}

// ---------------------------------------------------------------------------
// Freestanding / object-only output
// ---------------------------------------------------------------------------

// IR operations that need no runtime support. Everything else (strings, lists,
// classes, closures, globals, dynamic calls) is rejected in --freestanding.
static bool isFreestandingSafe(IROp op)
{
    switch (op)
    {
    case IROp::ConstNum:
    case IROp::Move:
    case IROp::LoadLocal:
    case IROp::StoreLocal:
    case IROp::LoadArg:
    case IROp::StoreArg:
    case IROp::Add:
    case IROp::Sub:
    case IROp::Mul:
    case IROp::Div:
    case IROp::Mod:
    case IROp::And:
    case IROp::Or:
    case IROp::Xor:
    case IROp::Shl:
    case IROp::Shr:
    case IROp::Not:
    case IROp::BitNot:
    case IROp::Neg:
    case IROp::CmpEq:
    case IROp::CmpNe:
    case IROp::CmpLt:
    case IROp::CmpLe:
    case IROp::CmpGt:
    case IROp::CmpGe:
    case IROp::Jump:
    case IROp::JumpIfFalse:
    case IROp::JumpIfTrue:
    case IROp::Return:
    case IROp::CallNative:
    case IROp::Intrinsic:
    case IROp::Nop:
        return true;
    default:
        return false;
    }
}

// Symbols a freestanding object may leave undefined; the boot/runtime code supplies
// them (see runtime/freestanding/boot.asm). They are only reached on error or slow paths.
static bool isAllowedFreestandingExtern(const std::string &sym)
{
    return sym == "aot_type_error_helper" || sym == "aot_add_slow_helper" || sym == "aot_values_equal_helper" ||
           sym == "jit_mod_helper";
}

bool AOTModule::compileToObject(ObjFunction *root, const std::string &outPath, const ObjectOptions &opt,
                                std::string &outError)
{
    if (!root)
    {
        outError = "null root function";
        return false;
    }
    if (!opt.freestanding)
    {
        outError = "compileToObject currently only supports freestanding output";
        return false;
    }
#if defined(__aarch64__) || defined(_M_ARM64) || defined(__arm__) || defined(_M_ARM) || defined(_WIN32) || \
    defined(__APPLE__)
    outError = "--freestanding currently targets x86-64 ELF and must be built on Linux x86-64";
    return false;
#else
    std::vector<ObjFunction *> funcs;
    std::unordered_map<ObjFunction *, std::string> funcSymbols;
    if (!IRLowering::collectReachableFunctions(root, funcs, funcSymbols, outError))
        return false;

    FreestandingInfo fsInfo;
    if (!IRLowering::buildFreestandingInfo(root, funcSymbols, fsInfo, outError))
        return false;

    auto entryIt = fsInfo.fnByGlobal.find(opt.entryFunction);
    if (entryIt == fsInfo.fnByGlobal.end())
    {
        outError = "--freestanding: entry function '" + opt.entryFunction + "' not found; declare `fn " +
                   opt.entryFunction + "() { ... }` at the top level";
        return false;
    }
    if (entryIt->second.arity != 0)
    {
        outError = "--freestanding: entry function '" + opt.entryFunction + "' must take no arguments";
        return false;
    }

    std::vector<x64::BackendResult> compiled;
    std::set<std::string> definedSymbols;
    for (ObjFunction *fn : funcs)
    {
        IRFunction ir;
        if (!IRLowering::lower(fn, ir, outError, &funcSymbols, funcSymbols[fn], &fsInfo))
            return false;
        IROptimizer::optimize(ir);

        for (const IRInstr &ins : ir.code)
        {
            if (!isFreestandingSafe(ins.op))
            {
                std::string what = ins.symbol.empty() ? std::string("operation #") + std::to_string(static_cast<int>(ins.op))
                                                      : "runtime helper '" + ins.symbol + "'";
                outError = "--freestanding: function '" + fn->name + "' uses a feature that needs the Trypillia runtime (" +
                           what + "); strings, lists, maps, classes, closures and global variables are not "
                                  "available on bare metal";
                return false;
            }
        }

        auto be = x64::X64ObjectBackend::compile(ir, x64::TargetAbi::SysV);
        if (!be.ok)
        {
            outError = "backend failed for '" + fn->name + "': " + be.error;
            return false;
        }
        definedSymbols.insert(be.entrySymbol);
        compiled.push_back(std::move(be));
    }

    compiled.push_back(
        x64::X64ObjectBackend::compileFreestandingStart(funcSymbols[root], entryIt->second.symbol, opt.frameBytes));
    definedSymbols.insert("trypillia_start");

    std::set<std::string> undef;
    for (const auto &be : compiled)
    {
        for (const auto &r : be.relocs)
        {
            if (definedSymbols.count(r.symbol))
                continue;
            if (!isAllowedFreestandingExtern(r.symbol))
            {
                outError = "--freestanding: object would depend on '" + r.symbol + "', which is not available on bare metal";
                return false;
            }
            undef.insert(r.symbol);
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
    return object::ElfWriter::write(outPath, compiled, undefList, outError);
#endif
}

} // namespace trypillia::aot
