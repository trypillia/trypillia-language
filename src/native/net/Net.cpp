#include "Net.h"

#ifdef TRYPILLIA_EMBEDDED

#include "../../../include/trypillia_embedded.h"
#include "../StdLib.h"

#include <cstring>
#include <string>
#include <vector>

#if defined(ESP_PLATFORM)
#define TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS 1
#include <esp_http_client.h>
#if __has_include(<esp_crt_bundle.h>)
#define TRYPILLIA_HAS_ESP_CRT_BUNDLE 1
#include <esp_crt_bundle.h>
#endif
#include <lwip/netdb.h>
#include <lwip/sockets.h>
#elif __has_include(<sys/socket.h>)
#define TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS 1
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace StdLib
{
namespace Net
{

static const trypillia_net_transport_t *activeTransport()
{
    return (currentVM && currentVM->hasNetTransport) ? &currentVM->netTransport : nullptr;
}

void setTransport(VM *vm, const trypillia_net_transport *transport)
{
    if (!vm)
        return;
    if (transport)
    {
        vm->netTransport = *transport;
        vm->hasNetTransport = true;
    }
    else
    {
        std::memset(&vm->netTransport, 0, sizeof(vm->netTransport));
        vm->hasNetTransport = false;
    }
}

static bool parseUrl(const std::string &url, std::string &host, int &port, std::string &path, bool &isHttps)
{
    size_t pos = 0;
    if (url.find("http://") == 0)
    {
        pos = 7;
        port = 80;
        isHttps = false;
    }
    else if (url.find("https://") == 0)
    {
        pos = 8;
        port = 443;
        isHttps = true;
    }
    else
    {
        return false;
    }

    size_t pathPos = url.find('/', pos);
    size_t colonPos = url.find(':', pos);

    if (pathPos == std::string::npos)
    {
        path = "/";
        pathPos = url.length();
    }
    else
    {
        path = url.substr(pathPos);
    }

    if (colonPos != std::string::npos && colonPos < pathPos)
    {
        host = url.substr(pos, colonPos - pos);
        try
        {
            port = std::stoi(url.substr(colonPos + 1, pathPos - colonPos - 1));
        }
        catch (...)
        {
            return false;
        }
    }
    else
    {
        host = url.substr(pos, pathPos - pos);
    }

    return !host.empty() && port > 0 && port <= 65535;
}

#if defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
static int bsdConnectTcp(const char *host, int port, std::string &errMsg)
{
    struct addrinfo hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    std::string portStr = std::to_string(port);
    struct addrinfo *res = nullptr;
    int gai = getaddrinfo(host, portStr.c_str(), &hints, &res);
    if (gai != 0 || !res)
    {
        errMsg = "DNS lookup failed";
        return -1;
    }

    int fd = -1;
    for (struct addrinfo *p = res; p != nullptr; p = p->ai_next)
    {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0)
            continue;
        if (connect(fd, p->ai_addr, p->ai_addrlen) == 0)
            break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);

    if (fd < 0)
        errMsg = "Connection failed";
    return fd;
}

static bool bsdSendAll(int fd, const char *data, size_t len)
{
    size_t sentTotal = 0;
    while (sentTotal < len)
    {
        int n = static_cast<int>(send(fd, data + sentTotal, len - sentTotal, 0));
        if (n <= 0)
            return false;
        sentTotal += static_cast<size_t>(n);
    }
    return true;
}
#endif

#if defined(ESP_PLATFORM)
static esp_err_t espHttpEventHandler(esp_http_client_event_t *evt)
{
    if (evt && evt->event_id == HTTP_EVENT_ON_DATA && evt->user_data && evt->data && evt->data_len > 0)
    {
        auto *response = static_cast<std::string *>(evt->user_data);
        response->append(static_cast<const char *>(evt->data), static_cast<size_t>(evt->data_len));
    }
    return ESP_OK;
}
#endif

static bool performHttpRequest(const std::string &method, const std::string &url, const std::string &body,
                               std::string &outBody, std::string &errMsg)
{
    if (const auto *tx = activeTransport(); tx && tx->http_request)
    {
        std::vector<char> outBuf(16384);
        size_t outLen = 0;
        char errBuf[256] = {0};
        int rc = tx->http_request(method.c_str(), url.c_str(), body.c_str(), outBuf.data(),
                                  outBuf.size(), &outLen, errBuf, sizeof(errBuf),
                                  tx->user_data);
        if (rc != 0)
        {
            errMsg = errBuf[0] ? std::string(errBuf) : "HTTP transport error";
            return false;
        }
        if (outLen > outBuf.size())
            outLen = outBuf.size();
        outBody.assign(outBuf.data(), outLen);
        return true;
    }

    std::string host;
    std::string path;
    int port = 0;
    bool isHttps = false;
    if (!parseUrl(url, host, port, path, isHttps))
    {
        errMsg = "Invalid URL";
        return false;
    }

#if defined(ESP_PLATFORM)
    std::string response;
    esp_http_client_config_t cfg = {};
    cfg.url = url.c_str();
    cfg.event_handler = espHttpEventHandler;
    cfg.user_data = &response;
#ifdef TRYPILLIA_HAS_ESP_CRT_BUNDLE
    if (isHttps)
    {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
#endif
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (!client)
    {
        errMsg = "Failed to initialize HTTP client";
        return false;
    }

    esp_http_client_set_method(client, method == "POST" ? HTTP_METHOD_POST : HTTP_METHOD_GET);
    if (method == "POST")
    {
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, body.c_str(), static_cast<int>(body.length()));
    }

    esp_err_t err = esp_http_client_perform(client);
    esp_http_client_cleanup(client);
    if (err != ESP_OK)
    {
        errMsg = "HTTP request failed";
        return false;
    }
    outBody = std::move(response);
    return true;
#elif defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
    if (isHttps)
    {
        errMsg = "HTTPS requires ESP-IDF esp_http_client or a custom Net transport";
        return false;
    }

    int fd = bsdConnectTcp(host.c_str(), port, errMsg);
    if (fd < 0)
        return false;

    std::string req;
    if (method == "POST")
    {
        req = "POST " + path + " HTTP/1.1\r\nHost: " + host +
              "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(body.length()) +
              "\r\nConnection: close\r\n\r\n" + body;
    }
    else
    {
        req = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
    }

    if (!bsdSendAll(fd, req.c_str(), req.length()))
    {
        close(fd);
        errMsg = "Failed to send HTTP request";
        return false;
    }

    std::string raw;
    std::string chunk(1024, '\0');
    int n = 0;
    while ((n = static_cast<int>(recv(fd, &chunk[0], chunk.size(), 0))) > 0)
    {
        raw.append(chunk.data(), static_cast<size_t>(n));
    }
    close(fd);

    if (n < 0 && raw.empty())
    {
        errMsg = "Failed to read HTTP response";
        return false;
    }

    size_t hdrEnd = raw.find("\r\n\r\n");
    outBody = (hdrEnd != std::string::npos) ? raw.substr(hdrEnd + 4) : raw;
    return true;
#else
    (void)body;
    errMsg = "Network transport not configured";
    return false;
#endif
}

static VMValue httpGet(int argCount, VMValue *args)
{
    if (argCount != 1 || !args[0].isString())
        return nullptr;

    std::string body;
    std::string err;
    if (!performHttpRequest("GET", args[0].asString()->flatten(), "", body, err))
        return makeResultErr(currentVM, err);

    return makeResultOk(currentVM, body);
}

static VMValue httpPost(int argCount, VMValue *args)
{
    if (argCount != 2 || !args[0].isString() || !args[1].isString())
        return nullptr;

    std::string body;
    std::string err;
    if (!performHttpRequest("POST", args[0].asString()->flatten(), args[1].asString()->flatten(), body, err))
        return makeResultErr(currentVM, err);

    return makeResultOk(currentVM, body);
}

struct SocketData
{
    int fd = -1;
    void *customHandle = nullptr;
    bool isCustom = false;
    void (*tcpClose)(void *handle, void *user_data) = nullptr;
    void *tcpUserData = nullptr;
};

static void closeSocketData(SocketData *data)
{
    if (!data)
        return;
    if (data->isCustom)
    {
        if (data->customHandle && data->tcpClose)
        {
            data->tcpClose(data->customHandle, data->tcpUserData);
        }
        data->customHandle = nullptr;
        data->tcpClose = nullptr;
        data->tcpUserData = nullptr;
        data->isCustom = false;
    }
#if defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
    if (data->fd >= 0)
    {
        close(data->fd);
        data->fd = -1;
    }
#endif
}

static void freeSocket(void *raw)
{
    if (raw)
    {
        auto *data = static_cast<SocketData *>(raw);
        closeSocketData(data);
        delete data;
    }
}

static VMValue socketConnect(int argCount, VMValue *args)
{
    if (argCount != 2 || !args[0].isString() || !args[1].isNumber())
        return nullptr;

    std::string host = args[0].asString()->flatten();
    int port = static_cast<int>(args[1].asNumber());
    auto *data = new SocketData();

    if (const auto *tx = activeTransport(); tx && tx->tcp_connect)
    {
        char errBuf[256] = {0};
        void *handle = tx->tcp_connect(host.c_str(), port, errBuf, sizeof(errBuf), tx->user_data);
        if (!handle)
        {
            delete data;
            return makeResultErr(currentVM, errBuf[0] ? std::string(errBuf) : "Connect failed");
        }
        data->customHandle = handle;
        data->isCustom = true;
        data->tcpClose = tx->tcp_close;
        data->tcpUserData = tx->user_data;
    }
#if defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
    else
    {
        std::string errMsg;
        int fd = bsdConnectTcp(host.c_str(), port, errMsg);
        if (fd < 0)
        {
            delete data;
            return makeResultErr(currentVM, errMsg.empty() ? "Connect failed" : errMsg);
        }
        data->fd = fd;
    }
#else
    else
    {
        delete data;
        return makeResultErr(currentVM, "Network transport not configured");
    }
#endif

    auto inst = new ObjInstance(currentVM->globals["Socket"].asClass());
    inst->nativeData = data;
    inst->freeFn = freeSocket;
    return makeResultOk(currentVM, inst);
}

static VMValue socketListen(int argCount, VMValue *args)
{
    if (argCount != 1 || !args[0].isNumber())
        return nullptr;

    int port = static_cast<int>(args[0].asNumber());
    auto *data = new SocketData();

    if (const auto *tx = activeTransport(); tx && tx->tcp_listen)
    {
        char errBuf[256] = {0};
        void *handle = tx->tcp_listen(port, errBuf, sizeof(errBuf), tx->user_data);
        if (!handle)
        {
            delete data;
            return makeResultErr(currentVM, errBuf[0] ? std::string(errBuf) : "Listen failed");
        }
        data->customHandle = handle;
        data->isCustom = true;
        data->tcpClose = tx->tcp_close;
        data->tcpUserData = tx->user_data;
    }
#if defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
    else
    {
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0)
        {
            delete data;
            return makeResultErr(currentVM, "Socket creation failed");
        }
        int opt = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        struct sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = INADDR_ANY;
        addr.sin_port = htons(static_cast<uint16_t>(port));

        if (bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) != 0 || listen(fd, 4) != 0)
        {
            close(fd);
            delete data;
            return makeResultErr(currentVM, "Bind/listen failed");
        }
        data->fd = fd;
    }
#else
    else
    {
        delete data;
        return makeResultErr(currentVM, "Network transport not configured");
    }
#endif

    auto inst = new ObjInstance(currentVM->globals["Socket"].asClass());
    inst->nativeData = data;
    inst->freeFn = freeSocket;
    return makeResultOk(currentVM, inst);
}

static VMValue socketAccept(int argCount, VMValue *args)
{
    (void)argCount;
    if (!args || !args[-1].isInstance())
        return nullptr;

    auto inst = args[-1].asInstance();
    auto *data = static_cast<SocketData *>(inst->nativeData);
    if (!data)
        return nullptr;

    auto *clientData = new SocketData();
    if (data->isCustom)
    {
        const auto *tx = activeTransport();
        if (!data->customHandle || !tx || !tx->tcp_accept)
        {
            delete clientData;
            return nullptr;
        }
        void *clientHandle = tx->tcp_accept(data->customHandle, tx->user_data);
        if (!clientHandle)
        {
            delete clientData;
            return nullptr;
        }
        clientData->customHandle = clientHandle;
        clientData->isCustom = true;
        clientData->tcpClose = tx->tcp_close;
        clientData->tcpUserData = tx->user_data;
    }
#if defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
    else if (data->fd >= 0)
    {
        int clientFd = accept(data->fd, nullptr, nullptr);
        if (clientFd < 0)
        {
            delete clientData;
            return nullptr;
        }
        clientData->fd = clientFd;
    }
#endif
    else
    {
        delete clientData;
        return nullptr;
    }

    auto clientInst = new ObjInstance(currentVM->globals["Socket"].asClass());
    clientInst->nativeData = clientData;
    clientInst->freeFn = freeSocket;
    return clientInst;
}

static VMValue socketSend(int argCount, VMValue *args)
{
    if (argCount < 1 || !args[0].isString() || !args[-1].isInstance())
        return makeResultErr(currentVM, "Invalid send arguments");

    auto inst = args[-1].asInstance();
    auto *data = static_cast<SocketData *>(inst->nativeData);
    if (!data)
        return makeResultErr(currentVM, "Socket is closed");

    std::string payload = args[0].asString()->flatten();
    if (data->isCustom)
    {
        const auto *tx = activeTransport();
        if (!data->customHandle || !tx || !tx->tcp_send)
            return makeResultErr(currentVM, "Socket send unavailable");
        int n = tx->tcp_send(data->customHandle, payload.c_str(), payload.length(), tx->user_data);
        return makeResultOk(currentVM, n >= 0);
    }
#if defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
    if (data->fd >= 0)
    {
        return makeResultOk(currentVM, bsdSendAll(data->fd, payload.c_str(), payload.length()));
    }
#endif
    return makeResultErr(currentVM, "Socket is closed");
}

static VMValue socketRecv(int argCount, VMValue *args)
{
    if (!args || !args[-1].isInstance())
        return makeResultErr(currentVM, "Invalid socket instance");

    auto inst = args[-1].asInstance();
    auto *data = static_cast<SocketData *>(inst->nativeData);
    if (!data)
        return makeResultErr(currentVM, "Socket is closed");

    int requested = 1024;
    if (argCount >= 1 && args[0].isNumber())
    {
        requested = static_cast<int>(args[0].asNumber());
        if (requested < 1)
            requested = 1;
        if (requested > 4096)
            requested = 4096;
    }

    std::string buf(static_cast<size_t>(requested), '\0');
    int ret = -1;
    if (data->isCustom)
    {
        const auto *tx = activeTransport();
        if (!data->customHandle || !tx || !tx->tcp_recv)
            return makeResultErr(currentVM, "Socket recv unavailable");
        ret = tx->tcp_recv(data->customHandle, &buf[0], buf.size(), tx->user_data);
    }
#if defined(TRYPILLIA_EMBEDDED_HAS_BSD_SOCKETS)
    else if (data->fd >= 0)
    {
        ret = static_cast<int>(recv(data->fd, &buf[0], buf.size(), 0));
    }
#endif
    else
    {
        return makeResultErr(currentVM, "Socket is closed");
    }

    if (ret <= 0)
        return makeResultOk(currentVM, std::string(""));
    buf.resize(static_cast<size_t>(ret));
    return makeResultOk(currentVM, buf);
}

static VMValue socketClose(int argCount, VMValue *args)
{
    (void)argCount;
    if (!args || !args[-1].isInstance())
        return makeResultOk(currentVM, true);

    auto inst = args[-1].asInstance();
    if (inst->nativeData)
    {
        auto *data = static_cast<SocketData *>(inst->nativeData);
        closeSocketData(data);
        delete data;
        inst->nativeData = nullptr;
    }
    return makeResultOk(currentVM, true);
}

void registerAll(VM *vm)
{
    currentVM = vm;
    auto http = new ObjClass("Http");
    http->statics["get"] = new ObjNative("get", 1, httpGet);
    http->statics["post"] = new ObjNative("post", 2, httpPost);
    vm->globals["Http"] = http;

    auto sock = new ObjClass("Socket");
    sock->statics["connect"] = new ObjNative("connect", 2, socketConnect);
    sock->statics["listen"] = new ObjNative("listen", 1, socketListen);
    sock->methods["accept"] = new ObjNative("accept", 0, socketAccept);
    sock->methods["send"] = new ObjNative("send", 1, socketSend);
    sock->methods["recv"] = new ObjNative("recv", -1, socketRecv);
    sock->methods["close"] = new ObjNative("close", 0, socketClose);
    vm->globals["Socket"] = sock;
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope)
{
    Symbol s;
    s.type = "class";
    s.isConst = true;
    s.name = "Http";
    scope->define(s);
    s.name = "Socket";
    scope->define(s);
}
#endif

} // namespace Net
} // namespace StdLib

#else // !TRYPILLIA_EMBEDDED

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>

#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "../StdLib.h"

namespace StdLib
{
namespace Net
{

static bool parseUrl(const std::string &url, std::string &host, int &port, std::string &path)
{
    size_t pos = 0;
    if (url.find("http://") == 0)
    {
        pos = 7;
        port = 80;
    }
    else if (url.find("https://") == 0)
    {
        pos = 8;
        port = 443;
    }
    else
        return false;

    size_t pathPos = url.find('/', pos);
    size_t colonPos = url.find(':', pos);

    if (pathPos == std::string::npos)
    {
        path = "/";
        pathPos = url.length();
    }
    else
        path = url.substr(pathPos);

    if (colonPos != std::string::npos && colonPos < pathPos)
    {
        host = url.substr(pos, colonPos - pos);
        try
        {
            port = std::stoi(url.substr(colonPos + 1, pathPos - colonPos - 1));
        }
        catch (...)
        {
            return false;
        }
    }
    else
        host = url.substr(pos, pathPos - pos);

    return true;
}

#include <psa/crypto.h>

static mbedtls_x509_crt cacert;
static bool is_psa_initialized = false;

static std::string makeHttpRequest(const std::string &host, int port, const std::string &requestStr, bool &success,
                                   std::string &errorMsg)
{
    if (!is_psa_initialized)
    {
        psa_crypto_init();
        mbedtls_x509_crt_init(&cacert);
        mbedtls_x509_crt_parse_file(&cacert, "/etc/ssl/certs/ca-certificates.crt");
        is_psa_initialized = true;
    }

    mbedtls_net_context fd;
    mbedtls_net_init(&fd);

    if (mbedtls_net_connect(&fd, host.c_str(), std::to_string(port).c_str(), MBEDTLS_NET_PROTO_TCP) != 0)
    {
        errorMsg = "Connection failed";
        success = false;
        return "";
    }

    if (port == 443)
    {
        mbedtls_entropy_context entropy;
        mbedtls_ctr_drbg_context ctr_drbg;
        mbedtls_ssl_context ssl;
        mbedtls_ssl_config conf;

        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_ctr_drbg_init(&ctr_drbg);
        mbedtls_entropy_init(&entropy);

        if (mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy, (const unsigned char *)"trypillia", 9) !=
                0 ||
            mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                        MBEDTLS_SSL_PRESET_DEFAULT) != 0)
        {
            errorMsg = "SSL setup failed";
            success = false;
            return "";
        }

        mbedtls_ssl_conf_max_version(&conf, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3);
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
        mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &ctr_drbg);
        mbedtls_ssl_setup(&ssl, &conf);
        mbedtls_ssl_set_hostname(&ssl, host.c_str());
        mbedtls_ssl_set_bio(&ssl, &fd, mbedtls_net_send, mbedtls_net_recv, NULL);

        int ret;
        while ((ret = mbedtls_ssl_handshake(&ssl)) != 0)
        {
            if (ret != MBEDTLS_ERR_SSL_WANT_READ && ret != MBEDTLS_ERR_SSL_WANT_WRITE)
            {
                errorMsg = "SSL handshake failed: " + std::to_string(ret);
                success = false;
                mbedtls_ssl_free(&ssl);
                mbedtls_ssl_config_free(&conf);
                mbedtls_ctr_drbg_free(&ctr_drbg);
                mbedtls_entropy_free(&entropy);
                mbedtls_net_free(&fd);
                return "";
            }
        }

        mbedtls_ssl_write(&ssl, (const unsigned char *)requestStr.c_str(), requestStr.length());

        std::string response;
        unsigned char buf[4096];
        while ((ret = mbedtls_ssl_read(&ssl, buf, sizeof(buf))) > 0)
            response.append((char *)buf, ret);

        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
        mbedtls_ctr_drbg_free(&ctr_drbg);
        mbedtls_entropy_free(&entropy);
        mbedtls_net_free(&fd);
        success = true;
        return response;
    }
    else
    {
        mbedtls_net_send(&fd, (const unsigned char *)requestStr.c_str(), requestStr.length());
        std::string response;
        unsigned char buf[4096];
        int ret;
        while ((ret = mbedtls_net_recv(&fd, buf, sizeof(buf))) > 0)
            response.append((char *)buf, ret);
        mbedtls_net_free(&fd);
        success = true;
        return response;
    }
}

static VMValue httpGet(int argCount, VMValue *args)
{
    if (argCount != 1 || !args[0].isString())
        return nullptr;
    std::string host, path;
    int port;
    if (!parseUrl(args[0].asString()->flatten(), host, port, path))
        return makeResultErr(currentVM, "Invalid URL");

    std::string req = "GET " + path + " HTTP/1.1\r\nHost: " + host + "\r\nConnection: close\r\n\r\n";
    bool success;
    std::string err;
    std::string res = makeHttpRequest(host, port, req, success, err);
    if (!success)
        return makeResultErr(currentVM, err);

    size_t body = res.find("\r\n\r\n");
    return makeResultOk(currentVM, body != std::string::npos ? res.substr(body + 4) : res);
}

static VMValue httpPost(int argCount, VMValue *args)
{
    if (argCount != 2 || !args[0].isString() || !args[1].isString())
        return nullptr;
    std::string host, path;
    int port;
    if (!parseUrl(args[0].asString()->flatten(), host, port, path))
        return makeResultErr(currentVM, "Invalid URL");

    std::string payload = args[1].asString()->flatten();
    std::string req = "POST " + path + " HTTP/1.1\r\nHost: " + host +
                      "\r\nContent-Type: application/json\r\nContent-Length: " + std::to_string(payload.length()) +
                      "\r\nConnection: close\r\n\r\n" + payload;
    bool success;
    std::string err;
    std::string res = makeHttpRequest(host, port, req, success, err);
    if (!success)
        return makeResultErr(currentVM, err);

    size_t body = res.find("\r\n\r\n");
    return makeResultOk(currentVM, body != std::string::npos ? res.substr(body + 4) : res);
}

struct SocketData
{
    mbedtls_net_context fd;
};
static void freeSocket(void *data)
{
    if (data)
    {
        mbedtls_net_free(&((SocketData *)data)->fd);
        delete (SocketData *)data;
    }
}

static VMValue socketConnect(int argCount, VMValue *args)
{
    if (argCount != 2 || !args[0].isString() || !args[1].isNumber())
        return nullptr;
    SocketData *data = new SocketData();
    mbedtls_net_init(&data->fd);
    if (mbedtls_net_connect(&data->fd, args[0].asString()->flatten().c_str(),
                            std::to_string((int)args[1].asNumber()).c_str(), MBEDTLS_NET_PROTO_TCP) != 0)
    {
        delete data;
        return makeResultErr(currentVM, "Connect failed");
    }
    auto inst = new ObjInstance(currentVM->globals["Socket"].asClass());
    inst->nativeData = data;
    inst->freeFn = freeSocket;
    return makeResultOk(currentVM, inst);
}

// TCP Server Support
static VMValue socketListen(int argCount, VMValue *args)
{
    if (argCount != 1 || !args[0].isNumber())
        return nullptr;
    SocketData *data = new SocketData();
    mbedtls_net_init(&data->fd);
    if (mbedtls_net_bind(&data->fd, NULL, std::to_string((int)args[0].asNumber()).c_str(), MBEDTLS_NET_PROTO_TCP) != 0)
    {
        delete data;
        return makeResultErr(currentVM, "Bind failed");
    }
    auto inst = new ObjInstance(currentVM->globals["Socket"].asClass());
    inst->nativeData = data;
    inst->freeFn = freeSocket;
    return makeResultOk(currentVM, inst);
}

static VMValue socketAccept(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    SocketData *data = (SocketData *)inst->nativeData;
    SocketData *clientData = new SocketData();
    mbedtls_net_init(&clientData->fd);
    if (mbedtls_net_accept(&data->fd, &clientData->fd, NULL, 0, NULL) != 0)
    {
        delete clientData;
        return nullptr;
    }
    auto clientInst = new ObjInstance(currentVM->globals["Socket"].asClass());
    clientInst->nativeData = clientData;
    clientInst->freeFn = freeSocket;
    return clientInst;
}

static VMValue socketSend(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    SocketData *data = (SocketData *)inst->nativeData;
    std::string p = args[0].asString()->flatten();
    return makeResultOk(currentVM, mbedtls_net_send(&data->fd, (const unsigned char *)p.c_str(), p.length()) >= 0);
}

static VMValue socketRecv(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    SocketData *data = (SocketData *)inst->nativeData;
    unsigned char buf[4096];
    int ret = mbedtls_net_recv(&data->fd, buf, 4096);
    return makeResultOk(currentVM, ret > 0 ? std::string((char *)buf, ret) : "");
}

static VMValue socketClose(int argCount, VMValue *args)
{
    auto inst = args[-1].asInstance();
    if (inst->nativeData)
    {
        mbedtls_net_free(&((SocketData *)inst->nativeData)->fd);
        inst->nativeData = nullptr;
    }
    return makeResultOk(currentVM, true);
}

void registerAll(VM *vm)
{
    currentVM = vm;
    auto http = new ObjClass("Http");
    http->statics["get"] = new ObjNative("get", 1, httpGet);
    http->statics["post"] = new ObjNative("post", 2, httpPost);
    vm->globals["Http"] = http;

    auto sock = new ObjClass("Socket");
    sock->statics["connect"] = new ObjNative("connect", 2, socketConnect);
    sock->statics["listen"] = new ObjNative("listen", 1, socketListen);
    sock->methods["accept"] = new ObjNative("accept", 0, socketAccept);
    sock->methods["send"] = new ObjNative("send", 1, socketSend);
    sock->methods["recv"] = new ObjNative("recv", -1, socketRecv);
    sock->methods["close"] = new ObjNative("close", 0, socketClose);
    vm->globals["Socket"] = sock;
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
void registerSymbols(SymbolTable *scope)
{
    Symbol s;
    s.type = "class";
    s.isConst = true;
    s.name = "Http";
    scope->define(s);
    s.name = "Socket";
    scope->define(s);
}
#endif
} // namespace Net
} // namespace StdLib
#endif // !TRYPILLIA_EMBEDDED
