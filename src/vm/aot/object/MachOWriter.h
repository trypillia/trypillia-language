#ifndef TRYPILLIA_MACHO_WRITER_H
#define TRYPILLIA_MACHO_WRITER_H

#include <string>
#include <vector>

#include "ElfWriter.h"

namespace trypillia::aot::object
{

// =============================================================
// MachOWriter — minimal 64-bit Mach-O MH_OBJECT (x86-64) writer.
//
// Emits a relocatable Mach-O object file consumable by Apple's
// `ld` / `clang` on macOS x86-64 (and Apple Silicon via Rosetta):
//
//   mach_header_64 (CPU_TYPE_X86_64, MH_OBJECT)
//   LC_SEGMENT_64  (unnamed segment with __TEXT,__text and __TEXT,__const)
//   LC_BUILD_VERSION (PLATFORM_MACOS)
//   LC_SYMTAB      (nlist_64 symbols + string table)
//
// C symbols automatically receive the Mach-O leading underscore `_`.
// Relocations use in-place implicit addends per the x86-64 Mach-O ABI.
// =============================================================

class MachOWriter
{
  public:
    static bool write(const std::string &path, const x64::BackendResult &func,
                      const std::vector<Symbol> &extraUndefined, std::string &err,
                      TargetArch arch = kDefaultTargetArch);

    static bool write(const std::string &path, const std::vector<x64::BackendResult> &funcs,
                      const std::vector<Symbol> &extraUndefined, std::string &err,
                      TargetArch arch = kDefaultTargetArch);
};

} // namespace trypillia::aot::object

#endif // TRYPILLIA_MACHO_WRITER_H
