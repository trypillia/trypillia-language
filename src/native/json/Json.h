#ifndef TRYPILLIA_JSON_H
#define TRYPILLIA_JSON_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace Json
{
void registerAll(VM *vm);
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
} // namespace Json
} // namespace StdLib

#endif
