#ifndef STD_RANDOM_H
#define STD_RANDOM_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace RandomModule
{
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
void registerAll(VM *vm);
} // namespace RandomModule
} // namespace StdLib

#endif
