#ifndef TRYPILLIA_NATIVE_FS_H
#define TRYPILLIA_NATIVE_FS_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace FS
{
void registerAll(VM *vm);
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
} // namespace FS
} // namespace StdLib

#endif
