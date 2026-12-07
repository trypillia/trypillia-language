#ifndef TRYPILLIA_NATIVE_NET_H
#define TRYPILLIA_NATIVE_NET_H

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
#include "../../frontend/symbol/SymbolTable.h"
#endif
#include "../../vm/core/VM.h"

#ifdef TRYPILLIA_EMBEDDED
struct trypillia_net_transport;
#endif

namespace StdLib
{
namespace Net
{
#ifdef TRYPILLIA_EMBEDDED
void setTransport(VM *vm, const trypillia_net_transport *transport);
#endif
void registerAll(VM *vm);
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope);
#endif
} // namespace Net
} // namespace StdLib

#endif
