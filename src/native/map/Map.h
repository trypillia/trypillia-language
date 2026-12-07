#ifndef STD_MAP_H
#define STD_MAP_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace MapModule
{
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
void registerAll(VM *vm);
} // namespace MapModule
} // namespace StdLib

#endif
