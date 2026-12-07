#ifndef STD_PROMISE_H
#define STD_PROMISE_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace PromiseModule
{
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
void registerAll(VM *vm);
} // namespace PromiseModule
} // namespace StdLib

#endif