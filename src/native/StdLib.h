#ifndef TRYPILLIA_STDLIB_H
#define TRYPILLIA_STDLIB_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../frontend/symbol/SymbolTable.h"
#endif
#include "../vm/core/VM.h"
#include "list/List.h"
#include "map/Map.h"
#ifndef TRYPILLIA_EMBEDDED
#include "os/OS.h"
#include "test/Test.h"
#endif
#include "regex/Regex.h"
#include "string/String.h"
#include "terminal/Terminal.h"

namespace StdLib
{
// Registers actual functions and objects in the VM
void registerAll(VM *vm);

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
// Registers symbol names in the compiler's semantic analyzer scope
void registerSymbols(SymbolTable *scope);
#endif

// Helpers for returning Result objects
VMValue makeResultOk(VM *vm, VMValue value);
VMValue makeResultErr(VM *vm, const std::string &message, double code = 0.0);
} // namespace StdLib

#endif
