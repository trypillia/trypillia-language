#ifndef STD_TERMINAL_H
#define STD_TERMINAL_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace TerminalModule
{
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
void registerAll(VM *vm);
} // namespace TerminalModule
} // namespace StdLib

#endif
