#ifndef STD_TIME_H
#define STD_TIME_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace TimeModule
{
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
void registerAll(VM *vm);
} // namespace TimeModule
} // namespace StdLib

#endif
