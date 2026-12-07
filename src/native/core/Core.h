#ifndef TRYPILLIA_NATIVE_CORE_H
#define TRYPILLIA_NATIVE_CORE_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace Core
{
using PrintCallback = void (*)(const char *text, void *userData);
void setPrintCallback(PrintCallback cb, void *userData = nullptr);
void setPrintCallback(VM *vm, PrintCallback cb, void *userData = nullptr);

void registerAll(VM *vm);
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
} // namespace Core
} // namespace StdLib

#endif
