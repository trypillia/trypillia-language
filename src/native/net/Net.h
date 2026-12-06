#ifndef TRYPILLIA_NATIVE_NET_H
#define TRYPILLIA_NATIVE_NET_H

#include "../../frontend/symbol/SymbolTable.h"
#include "../../vm/core/VM.h"

#ifdef TRYPILLIA_EMBEDDED
struct trypillia_net_transport;
#endif

namespace StdLib
{
namespace Net
{
#ifdef TRYPILLIA_EMBEDDED
void setTransport(const trypillia_net_transport *transport);
#endif
void registerAll(VM *vm);
void registerSymbols(SymbolTable *scope);
} // namespace Net
} // namespace StdLib

#endif
