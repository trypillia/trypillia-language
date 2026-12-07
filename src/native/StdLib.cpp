#include "core/Core.h"
#include "crypto/Crypto.h"
#include "fs/FS.h"
#include "json/Json.h"
#include "list/List.h"
#include "map/Map.h"
#include "math/Math.h"
#include "net/Net.h"
#include "net/WebSocket.h"
#include "promise/Promise.h"
#include "random/Random.h"
#include "regex/Regex.h"
#include "string/String.h"
#include "terminal/Terminal.h"
#include "time/Time.h"
#ifndef TRYPILLIA_EMBEDDED
#include "ffi/FFI.h"
#include "os/OS.h"
#include "test/Test.h"
#include "worker/Worker.h"
#endif

namespace StdLib
{
void registerAll(VM *vm)
{
    Core::registerAll(vm);
    Math::registerAll(vm);
    CryptoModule::registerAll(vm);
    FS::registerAll(vm);
    Net::registerAll(vm);
    WebSocketModule::registerAll(vm);
    TerminalModule::registerAll(vm);
    Json::registerAll(vm);
    StringModule::registerAll(vm);
    TimeModule::registerAll(vm);
    ListModule::registerAll(vm);
    RandomModule::registerAll(vm);
    RegexModule::registerAll(vm);
    MapModule::registerAll(vm);
    PromiseModule::registerAll(vm);
#ifndef TRYPILLIA_EMBEDDED
    OSModule::registerAll(vm);
    WorkerModule::registerAll(vm);
    Test::registerAll(vm);
    FFIModule::registerAll(vm);
#endif
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope)
{
    Core::registerSymbols(scope);
    Math::registerSymbols(scope);
    CryptoModule::registerSymbols(scope);
    FS::registerSymbols(scope);
    Net::registerSymbols(scope);
    WebSocketModule::registerSymbols(scope);
    TerminalModule::registerSymbols(scope);
    Json::registerSymbols(scope);
    StringModule::registerSymbols(scope);
    TimeModule::registerSymbols(scope);
    ListModule::registerSymbols(scope);
    RandomModule::registerSymbols(scope);
    RegexModule::registerSymbols(scope);
    MapModule::registerSymbols(scope);
    PromiseModule::registerSymbols(scope);
#ifndef TRYPILLIA_EMBEDDED
    OSModule::registerSymbols(scope);
    WorkerModule::registerSymbols(scope);
    Test::registerSymbols(scope);
    FFIModule::registerSymbols(scope);
#endif
}
#endif

VMValue makeResultOk(VM *vm, VMValue value)
{
    auto klass = vm->globals["Result"].asClass();
    auto instance = new ObjInstance(klass);
    instance->fields["value"] = value;
    instance->fields["isOk"] = true;
    return instance;
}

VMValue makeResultErr(VM *vm, const std::string &message, double code)
{
    auto errClass = vm->globals["Error"].asClass();
    auto errInst = new ObjInstance(errClass);
    errInst->fields["message"] = VMValue(message);
    errInst->fields["code"] = code;

    auto resClass = vm->globals["Result"].asClass();
    auto resInst = new ObjInstance(resClass);
    resInst->fields["error"] = errInst;
    resInst->fields["isOk"] = false;
    return resInst;
}
} // namespace StdLib
