#include "WebSocket.h"

#ifdef TRYPILLIA_EMBEDDED

#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

#include "../StdLib.h"

#if defined(ESP_PLATFORM)
#define TRYPILLIA_WS_HAS_BSD_SOCKETS 1
#include <lwip/sockets.h>
#elif __has_include(<sys/socket.h>)
#define TRYPILLIA_WS_HAS_BSD_SOCKETS 1
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace StdLib
{
namespace WebSocketModule
{

struct WSServerData
{
    int fd = -1;
};

struct WSClientData
{
    int fd = -1;
};

static void closeFd(int &fd)
{
#if defined(TRYPILLIA_WS_HAS_BSD_SOCKETS)
    if (fd >= 0)
    {
        close(fd);
        fd = -1;
    }
#else
    fd = -1;
#endif
}

static void freeServer(void *raw)
{
    auto *data = static_cast<WSServerData *>(raw);
    if (data)
    {
        closeFd(data->fd);
        delete data;
    }
}

static void freeClient(void *raw)
{
    auto *data = static_cast<WSClientData *>(raw);
    if (data)
    {
        closeFd(data->fd);
        delete data;
    }
}

#if defined(TRYPILLIA_WS_HAS_BSD_SOCKETS)
static bool wsSendAll(int fd, const uint8_t *data, size_t len)
{
    size_t sent = 0;
    while (sent < len)
    {
        int n = static_cast<int>(send(fd, reinterpret_cast<const char *>(data + sent), len - sent, 0));
        if (n <= 0)
            return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

static bool wsReadExact(int fd, uint8_t *buf, size_t len)
{
    size_t got = 0;
    while (got < len)
    {
        int n = static_cast<int>(recv(fd, reinterpret_cast<char *>(buf + got), len - got, 0));
        if (n <= 0)
            return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

static std::string extractHeader(const std::string &request, const std::string &header)
{
    size_t pos = request.find(header + ": ");
    if (pos == std::string::npos)
        return "";
    pos += header.length() + 2;
    size_t end = request.find("\r\n", pos);
    return (end == std::string::npos) ? "" : request.substr(pos, end - pos);
}
#endif

static VMValue wsServerCreate(int argCount, VMValue *args)
{
    if (argCount != 1 || !args[0].isNumber())
        return makeResultErr(currentVM, "Invalid port");
    int port = static_cast<int>(args[0].asNumber());
    if (port < 0 || port > 65535)
        return makeResultErr(currentVM, "Invalid port");

#if defined(TRYPILLIA_WS_HAS_BSD_SOCKETS)
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return makeResultErr(currentVM, "Socket creation failed");

    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(static_cast<uint16_t>(port));

    if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 || listen(fd, 4) != 0)
    {
        close(fd);
        return makeResultErr(currentVM, "Bind failed");
    }

    auto *data = new WSServerData{fd};
    auto inst = new ObjInstance(currentVM->globals["WebSocketServer"].asClass());
    inst->nativeData = data;
    inst->freeFn = freeServer;
    return makeResultOk(currentVM, inst);
#else
    (void)port;
    return makeResultErr(currentVM, "WebSocket transport not configured");
#endif
}

static VMValue wsServerAccept(int argCount, VMValue *args)
{
    (void)argCount;
    if (!args || !args[-1].isInstance())
        return makeResultErr(currentVM, "Invalid WebSocketServer");

    auto inst = args[-1].asInstance();
    auto *data = static_cast<WSServerData *>(inst->nativeData);
    if (!data || data->fd < 0)
        return makeResultErr(currentVM, "Server socket closed");

#if defined(TRYPILLIA_WS_HAS_BSD_SOCKETS)
    int clientFd = accept(data->fd, nullptr, nullptr);
    if (clientFd < 0)
        return makeResultErr(currentVM, "Accept failed");

    std::string request;
    request.reserve(1024);
    std::string chunk(512, '\0');
    while (request.find("\r\n\r\n") == std::string::npos && request.size() < 4096)
    {
        int r = static_cast<int>(recv(clientFd, &chunk[0], chunk.size(), 0));
        if (r <= 0)
            break;
        request.append(chunk.data(), static_cast<size_t>(r));
    }

    std::string wsKey = extractHeader(request, "Sec-WebSocket-Key");
    if (wsKey.empty())
    {
        const char *bad = "HTTP/1.1 400 Bad Request\r\n\r\n";
        wsSendAll(clientFd, reinterpret_cast<const uint8_t *>(bad), std::strlen(bad));
        close(clientFd);
        return makeResultErr(currentVM, "Not a websocket");
    }

    if (!currentVM->globals.count("Crypto"))
    {
        close(clientFd);
        return makeResultErr(currentVM, "Crypto module required for WebSocket");
    }

    VMValue shaArg[1] = {wsKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"};
    auto cryptoClass = currentVM->globals["Crypto"].asClass();
    auto shaFn = cryptoClass->statics["sha1Base64"].asNative();
    VMValue res = shaFn->function(1, shaArg);
    if (!res.isInstance() || !res.asInstance()->fields.count("value"))
    {
        close(clientFd);
        return makeResultErr(currentVM, "WebSocket handshake hash failed");
    }

    std::string acceptKey = res.asInstance()->fields["value"].asString()->flatten();
    std::string response = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: "
                           "Upgrade\r\nSec-WebSocket-Accept: " +
                           acceptKey + "\r\n\r\n";
    if (!wsSendAll(clientFd, reinterpret_cast<const uint8_t *>(response.data()), response.length()))
    {
        close(clientFd);
        return makeResultErr(currentVM, "Handshake send failed");
    }

    auto *clientData = new WSClientData{clientFd};
    auto wsInst = new ObjInstance(currentVM->globals["WebSocket"].asClass());
    wsInst->nativeData = clientData;
    wsInst->freeFn = freeClient;
    return makeResultOk(currentVM, wsInst);
#else
    return makeResultErr(currentVM, "WebSocket transport not configured");
#endif
}

static VMValue wsSend(int argCount, VMValue *args)
{
    if (argCount != 1 || !args[0].isString() || !args[-1].isInstance())
        return makeResultErr(currentVM, "Invalid WebSocket send arguments");

    auto inst = args[-1].asInstance();
    auto *data = static_cast<WSClientData *>(inst->nativeData);
    if (!data || data->fd < 0)
        return makeResultErr(currentVM, "WebSocket closed");

#if defined(TRYPILLIA_WS_HAS_BSD_SOCKETS)
    std::string msg = args[0].asString()->flatten();
    std::vector<uint8_t> frame;
    frame.reserve(msg.length() + 10);
    frame.push_back(0x81);
    size_t len = msg.length();

    if (len <= 125)
    {
        frame.push_back(static_cast<uint8_t>(len));
    }
    else if (len <= 65535)
    {
        frame.push_back(126);
        frame.push_back(static_cast<uint8_t>((len >> 8) & 0xFF));
        frame.push_back(static_cast<uint8_t>(len & 0xFF));
    }
    else
    {
        frame.push_back(127);
        for (int i = 7; i >= 0; --i)
            frame.push_back(static_cast<uint8_t>((len >> (i * 8)) & 0xFF));
    }

    frame.insert(frame.end(), msg.begin(), msg.end());
    return makeResultOk(currentVM, wsSendAll(data->fd, frame.data(), frame.size()));
#else
    return makeResultErr(currentVM, "WebSocket transport not configured");
#endif
}

static VMValue wsRecv(int argCount, VMValue *args)
{
    (void)argCount;
    if (!args || !args[-1].isInstance())
        return makeResultErr(currentVM, "Invalid WebSocket");

    auto inst = args[-1].asInstance();
    auto *data = static_cast<WSClientData *>(inst->nativeData);
    if (!data || data->fd < 0)
        return makeResultErr(currentVM, "WebSocket closed");

#if defined(TRYPILLIA_WS_HAS_BSD_SOCKETS)
    uint8_t header[2] = {0, 0};
    if (!wsReadExact(data->fd, header, 2))
        return makeResultErr(currentVM, "Closed");

    uint8_t opcode = header[0] & 0x0F;
    bool masked = (header[1] & 0x80) != 0;
    uint64_t len = header[1] & 0x7F;

    if (opcode == 0x8)
        return makeResultErr(currentVM, "Closed by client");

    if (len == 126)
    {
        uint8_t ext[2] = {0, 0};
        if (!wsReadExact(data->fd, ext, 2))
            return makeResultErr(currentVM, "Read error");
        len = (static_cast<uint64_t>(ext[0]) << 8) | ext[1];
    }
    else if (len == 127)
    {
        uint8_t ext[8] = {0};
        if (!wsReadExact(data->fd, ext, 8))
            return makeResultErr(currentVM, "Read error");
        len = 0;
        for (int i = 0; i < 8; ++i)
            len = (len << 8) | ext[i];
    }

    if (len > 65536)
        return makeResultErr(currentVM, "WebSocket frame too large");

    uint8_t mask[4] = {0};
    if (masked && !wsReadExact(data->fd, mask, 4))
        return makeResultErr(currentVM, "Read error");

    std::string payload(static_cast<size_t>(len), '\0');
    if (len > 0 && !wsReadExact(data->fd, reinterpret_cast<uint8_t *>(&payload[0]), static_cast<size_t>(len)))
        return makeResultErr(currentVM, "Read error");

    if (masked)
    {
        for (size_t i = 0; i < static_cast<size_t>(len); ++i)
            payload[i] = static_cast<char>(static_cast<uint8_t>(payload[i]) ^ mask[i % 4]);
    }
    return makeResultOk(currentVM, payload);
#else
    return makeResultErr(currentVM, "WebSocket transport not configured");
#endif
}

static VMValue wsClose(int argCount, VMValue *args)
{
    (void)argCount;
    if (!args || !args[-1].isInstance())
        return makeResultOk(currentVM, true);

    auto inst = args[-1].asInstance();
    if (inst->nativeData)
    {
        auto *data = static_cast<WSClientData *>(inst->nativeData);
#if defined(TRYPILLIA_WS_HAS_BSD_SOCKETS)
        if (data->fd >= 0)
        {
            const uint8_t frame[2] = {0x88, 0x00};
            wsSendAll(data->fd, frame, 2);
            closeFd(data->fd);
        }
#endif
        delete data;
        inst->nativeData = nullptr;
    }
    return makeResultOk(currentVM, true);
}

void registerAll(VM *vm)
{
    currentVM = vm;
    auto srv = new ObjClass("WebSocketServer");
    srv->statics["create"] = new ObjNative("create", 1, wsServerCreate);
    srv->methods["accept"] = new ObjNative("accept", 0, wsServerAccept);
    vm->globals["WebSocketServer"] = srv;

    auto ws = new ObjClass("WebSocket");
    ws->methods["send"] = new ObjNative("send", 1, wsSend);
    ws->methods["recv"] = new ObjNative("recv", 0, wsRecv);
    ws->methods["close"] = new ObjNative("close", 0, wsClose);
    vm->globals["WebSocket"] = ws;
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope)
{
    Symbol s;
    s.type = "class";
    s.isConst = true;
    s.name = "WebSocketServer";
    scope->define(s);
    s.name = "WebSocket";
    scope->define(s);
}
#endif

} // namespace WebSocketModule
} // namespace StdLib

#else // !TRYPILLIA_EMBEDDED

#include <mbedtls/net_sockets.h>

#include <cstring>
#include <iostream>
#include <sstream>
#include <vector>

#include "../StdLib.h"
#include "../crypto/Crypto.h"

namespace StdLib
{
namespace WebSocketModule
{

struct WSServerData
{
    mbedtls_net_context fd;
};
struct WSClientData
{
    mbedtls_net_context fd;
};

static void freeServer(void *data)
{
    if (data)
    {
        mbedtls_net_free(&((WSServerData *)data)->fd);
        delete (WSServerData *)data;
    }
}

static void freeClient(void *data)
{
    if (data)
    {
        mbedtls_net_free(&((WSClientData *)data)->fd);
        delete (WSClientData *)data;
    }
}

static VMValue wsServerCreate(int argCount, VMValue *args)
{
    if (argCount != 1 || !args[0].isNumber())
        return makeResultErr(currentVM, "Invalid port");
    int port = (int)args[0].asNumber();

    WSServerData *data = new WSServerData();
    mbedtls_net_init(&data->fd);

    if (mbedtls_net_bind(&data->fd, NULL, std::to_string(port).c_str(), MBEDTLS_NET_PROTO_TCP) != 0)
    {
        delete data;
        return makeResultErr(currentVM, "Bind failed");
    }

    auto inst = new ObjInstance(currentVM->globals["WebSocketServer"].asClass());
    inst->nativeData = data;
    inst->freeFn = freeServer;
    return makeResultOk(currentVM, inst);
}

static std::string extractHeader(const std::string &request, const std::string &header)
{
    size_t pos = request.find(header + ": ");
    if (pos == std::string::npos)
        return "";
    pos += header.length() + 2;
    size_t end = request.find("\r\n", pos);
    return (end == std::string::npos) ? "" : request.substr(pos, end - pos);
}

static VMValue wsServerAccept(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    WSServerData *data = (WSServerData *)inst->nativeData;

    mbedtls_net_context client_fd;
    mbedtls_net_init(&client_fd);
    if (mbedtls_net_accept(&data->fd, &client_fd, NULL, 0, NULL) != 0)
    {
        return makeResultErr(currentVM, "Accept failed");
    }

    unsigned char buffer[4096] = {0};
    int ret = mbedtls_net_recv(&client_fd, buffer, 4095);
    if (ret <= 0)
    {
        mbedtls_net_free(&client_fd);
        return makeResultErr(currentVM, "Handshake read failed");
    }

    std::string request((char *)buffer);
    std::string wsKey = extractHeader(request, "Sec-WebSocket-Key");
    if (wsKey.empty())
    {
        const char *bad = "HTTP/1.1 400 Bad Request\r\n\r\n";
        mbedtls_net_send(&client_fd, (const unsigned char *)bad, strlen(bad));
        mbedtls_net_free(&client_fd);
        return makeResultErr(currentVM, "Not a websocket");
    }

    VMValue shaArg[1] = {wsKey + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"};
    auto cryptoClass = currentVM->globals["Crypto"].asClass();
    auto shaFn = cryptoClass->statics["sha1Base64"].asNative();
    VMValue res = shaFn->function(1, shaArg);

    std::string acceptKey = res.asInstance()->fields["value"].asString()->flatten();
    std::string response = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: "
                           "Upgrade\r\nSec-WebSocket-Accept: " +
                           acceptKey + "\r\n\r\n";
    mbedtls_net_send(&client_fd, (const unsigned char *)response.c_str(), response.length());

    WSClientData *clientData = new WSClientData{client_fd};
    auto wsInst = new ObjInstance(currentVM->globals["WebSocket"].asClass());
    wsInst->nativeData = clientData;
    wsInst->freeFn = freeClient;
    return makeResultOk(currentVM, wsInst);
}

static VMValue wsSend(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    WSClientData *data = (WSClientData *)inst->nativeData;
    std::string msg = args[0].asString()->flatten();
    std::vector<uint8_t> frame = {0x81};
    size_t len = msg.length();

    if (len <= 125)
        frame.push_back((uint8_t)len);
    else if (len <= 65535)
    {
        frame.push_back(126);
        frame.push_back((len >> 8) & 0xFF);
        frame.push_back(len & 0xFF);
    }
    else
    {
        frame.push_back(127);
        for (int i = 7; i >= 0; i--)
            frame.push_back((len >> (i * 8)) & 0xFF);
    }

    frame.insert(frame.end(), msg.begin(), msg.end());
    return makeResultOk(currentVM, mbedtls_net_send(&data->fd, frame.data(), frame.size()) >= 0);
}

static VMValue wsRecv(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    WSClientData *data = (WSClientData *)inst->nativeData;
    uint8_t header[2];
    if (mbedtls_net_recv(&data->fd, header, 2) <= 0)
        return makeResultErr(currentVM, "Closed");

    uint8_t opcode = header[0] & 0x0F;
    bool masked = (header[1] & 0x80) != 0;
    uint64_t len = header[1] & 0x7F;

    if (opcode == 0x8)
        return makeResultErr(currentVM, "Closed by client");

    if (len == 126)
    {
        uint8_t ext[2];
        mbedtls_net_recv(&data->fd, ext, 2);
        len = (uint64_t(ext[0]) << 8) | ext[1];
    }
    else if (len == 127)
    {
        uint8_t ext[8];
        mbedtls_net_recv(&data->fd, ext, 8);
        len = 0;
        for (int i = 0; i < 8; i++)
            len = (len << 8) | ext[i];
    }

    uint8_t mask[4] = {0};
    if (masked)
        mbedtls_net_recv(&data->fd, mask, 4);

    std::vector<uint8_t> payload(static_cast<size_t>(len));
    size_t total = 0;
    while (total < len)
    {
        int r = mbedtls_net_recv(&data->fd, payload.data() + total, static_cast<size_t>(len - total));
        if (r <= 0)
            return makeResultErr(currentVM, "Read error");
        total += static_cast<size_t>(r);
    }

    if (masked)
        for (size_t i = 0; i < static_cast<size_t>(len); i++)
            payload[i] ^= mask[i % 4];
    return makeResultOk(currentVM, std::string(payload.begin(), payload.end()));
}

static VMValue wsClose(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    if (inst->nativeData)
    {
        uint8_t frame[] = {0x88, 0x00};
        mbedtls_net_send(&((WSClientData *)inst->nativeData)->fd, frame, 2);
        mbedtls_net_free(&((WSClientData *)inst->nativeData)->fd);
        inst->nativeData = nullptr;
    }
    return makeResultOk(currentVM, true);
}

void registerAll(VM *vm)
{
    currentVM = vm;
    auto srv = new ObjClass("WebSocketServer");
    srv->statics["create"] = new ObjNative("create", 1, wsServerCreate);
    srv->methods["accept"] = new ObjNative("accept", 0, wsServerAccept);
    vm->globals["WebSocketServer"] = srv;

    auto ws = new ObjClass("WebSocket");
    ws->methods["send"] = new ObjNative("send", 1, wsSend);
    ws->methods["recv"] = new ObjNative("recv", 0, wsRecv);
    ws->methods["close"] = new ObjNative("close", 0, wsClose);
    vm->globals["WebSocket"] = ws;
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope)
{
    Symbol s;
    s.type = "class";
    s.isConst = true;
    s.name = "WebSocketServer";
    scope->define(s);
    s.name = "WebSocket";
    scope->define(s);
}
#endif
} // namespace WebSocketModule
} // namespace StdLib
#endif // !TRYPILLIA_EMBEDDED
