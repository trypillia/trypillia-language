#ifndef TRYPILLIA_WEBSOCKET_H
#define TRYPILLIA_WEBSOCKET_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

namespace StdLib
{
namespace WebSocketModule
{
void registerAll(VM *vm);
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
} // namespace WebSocketModule
} // namespace StdLib

#endif
