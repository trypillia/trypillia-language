#ifndef TRYPILLIA_COFF_WRITER_H
#define TRYPILLIA_COFF_WRITER_H

#include <string>
#include <vector>

#include "ElfWriter.h"

namespace trypillia::aot::object
{

// =============================================================
// CoffWriter — minimal PE/COFF x86-64 (.obj) writer for Windows.
//
// Emits a relocatable COFF object file consumable by MSVC `link.exe`
// / `cl.exe` / `lld-link` on Windows x86-64:
//
//   COFF File Header (IMAGE_FILE_MACHINE_AMD64)
//   Section Headers  (.text, .rdata)
//   Section Data     (.text bytes + .text relocations, .rdata bytes)
//   Symbol Table     (18-byte COFF symbols, no leading underscore on x64)
//   String Table     (4-byte size prefix + NUL-terminated long names)
// =============================================================

class CoffWriter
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

#endif // TRYPILLIA_COFF_WRITER_H
