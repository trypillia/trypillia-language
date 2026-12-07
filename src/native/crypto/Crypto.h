#ifndef TRYPILLIA_CRYPTO_H
#define TRYPILLIA_CRYPTO_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace CryptoModule
{
void registerAll(VM *vm);
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
} // namespace CryptoModule
} // namespace StdLib

#endif
