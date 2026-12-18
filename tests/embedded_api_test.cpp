#include "trypillia_embedded.h"

#include <arpa/inet.h>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <map>
#include <netinet/in.h>
#include <string>
#include <sys/socket.h>
#include <thread>
#include <unistd.h>
#include <vector>

struct GpioSimState
{
    int pins[40] = {0};
    int writes = 0;
};

static void testPrintCallback(const char *text, void *userData)
{
    auto *lines = static_cast<std::vector<std::string> *>(userData);
    lines->emplace_back(text ? text : "");
}

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
static trypillia_val_t nativeGpioWrite(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    if (argc != 2 || argv[0].type != TRYPILLIA_VAL_NUMBER || argv[1].type != TRYPILLIA_VAL_NUMBER)
        return trypillia_val_bool(0);

    auto *gpio = static_cast<GpioSimState *>(userData);
    int pin = static_cast<int>(argv[0].as.number);
    int val = static_cast<int>(argv[1].as.number);
    if (pin < 0 || pin >= 40)
        return trypillia_val_bool(0);

    gpio->pins[pin] = val ? 1 : 0;
    gpio->writes++;
    return trypillia_val_bool(1);
}

static trypillia_val_t nativeGpioRead(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    if (argc != 1 || argv[0].type != TRYPILLIA_VAL_NUMBER)
        return trypillia_val_nil();

    auto *gpio = static_cast<GpioSimState *>(userData);
    int pin = static_cast<int>(argv[0].as.number);
    if (pin < 0 || pin >= 40)
        return trypillia_val_nil();

    return trypillia_val_number(static_cast<double>(gpio->pins[pin]));
}

static trypillia_val_t nativeEchoGreeting(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    (void)userData;
    static std::string buf;
    if (argc != 1 || argv[0].type != TRYPILLIA_VAL_STRING)
        return trypillia_val_string("");
    buf = std::string("hi:") + argv[0].as.string;
    return trypillia_val_string(buf.c_str());
}

struct MockHttpCapture
{
    std::string lastMethod;
    std::string lastUrl;
    std::string lastBody;
};

static int mockHttpRequest(const char *method, const char *url, const char *body, char *outBuf, size_t outCap,
                           size_t *outLen, char *errBuf, size_t errCap, void *userData)
{
    (void)errBuf;
    (void)errCap;
    auto *cap = static_cast<MockHttpCapture *>(userData);
    cap->lastMethod = method ? method : "";
    cap->lastUrl = url ? url : "";
    cap->lastBody = body ? body : "";

    std::string resp = "mock:" + cap->lastMethod + ":" + cap->lastUrl + ":" + cap->lastBody;
    size_t copyLen = resp.size() < outCap ? resp.size() : outCap;
    std::memcpy(outBuf, resp.data(), copyLen);
    *outLen = copyLen;
    return 0;
}

static int bindLoopbackEphemeral(uint16_t *outPort)
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    assert(fd >= 0);
    int opt = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    assert(bind(fd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0);

    socklen_t len = sizeof(addr);
    assert(getsockname(fd, reinterpret_cast<struct sockaddr *>(&addr), &len) == 0);
    *outPort = ntohs(addr.sin_port);
    return fd;
}

struct ServerAcceptTrigger
{
    std::thread clientThread;
    std::string clientReceived;
};

static trypillia_val_t nativeTriggerClient(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    assert(argc == 1 && argv[0].type == TRYPILLIA_VAL_NUMBER);
    int port = static_cast<int>(argv[0].as.number);
    auto *state = static_cast<ServerAcceptTrigger *>(userData);

    state->clientThread = std::thread([port, state]() {
        int cfd = socket(AF_INET, SOCK_STREAM, 0);
        assert(cfd >= 0);
        struct sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = htons(static_cast<uint16_t>(port));
        assert(connect(cfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0);

        const char *msg = "hello-esp32";
        assert(send(cfd, msg, std::strlen(msg), 0) == static_cast<ssize_t>(std::strlen(msg)));

        char buf[128] = {0};
        ssize_t n = recv(cfd, buf, sizeof(buf) - 1, 0);
        if (n > 0)
            state->clientReceived.assign(buf, static_cast<size_t>(n));
        close(cfd);
    });
    return trypillia_val_bool(1);
}

static void runNetTests()
{
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);

    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);

    // A. Pluggable custom transport hook (simulating HTTPS / custom MCU stack)
    MockHttpCapture mockCap;
    trypillia_net_transport_t custom = {};
    custom.http_request = mockHttpRequest;
    custom.user_data = &mockCap;
    trypillia_set_net_transport(vm, &custom);

    const char *customScript = R"(
        let g = Http.get("https://esp32.local/status");
        let payload = Json.stringify({"led": 1});
        let p = Http.post("https://esp32.local/cmd", payload);
        print("mock_get", g.isOk, g.unwrap());
        print("mock_post", p.isOk, p.unwrap());
    )";
    assert(trypillia_eval(vm, customScript, "net_custom.try") == TRYPILLIA_OK);
    assert(printed.size() == 2);
    assert(printed[0] == "mock_get true mock:GET:https://esp32.local/status:");
    assert(printed[1].rfind("mock_post true mock:POST:https://esp32.local/cmd:", 0) == 0);
    assert(mockCap.lastBody.find("led") != std::string::npos);

    // Clear custom transport to restore POSIX sockets
    trypillia_set_net_transport(vm, nullptr);
    printed.clear();

    // B. POSIX loopback Socket.connect / send / recv / double close
    uint16_t echoPort = 0;
    int echoSrv = bindLoopbackEphemeral(&echoPort);
    assert(listen(echoSrv, 1) == 0);
    std::thread echoThread([echoSrv]() {
        int cfd = accept(echoSrv, nullptr, nullptr);
        assert(cfd >= 0);
        char buf[64] = {0};
        ssize_t n = recv(cfd, buf, sizeof(buf) - 1, 0);
        assert(n == 4 && std::string(buf, 4) == "ping");
        assert(send(cfd, "pong", 4, 0) == 4);
        close(cfd);
        close(echoSrv);
    });

    std::string connectScript =
        "let res = Socket.connect(\"127.0.0.1\", " + std::to_string(echoPort) + ");\n"
        "let s = res.unwrap();\n"
        "let sr = s.send(\"ping\");\n"
        "let rr = s.recv(64);\n"
        "print(\"sock_client\", res.isOk, sr.unwrap(), rr.unwrap(), s.close().unwrap(), s.close().unwrap());\n";
    assert(trypillia_eval(vm, connectScript.c_str(), "net_sock_connect.try") == TRYPILLIA_OK);
    echoThread.join();
    assert(printed.size() == 1 && printed[0] == "sock_client true true pong true true");
    printed.clear();

    // C. POSIX loopback Socket.listen / accept
    uint16_t srvPort = 0;
    int probeFd = bindLoopbackEphemeral(&srvPort);
    close(probeFd);

    ServerAcceptTrigger trigger;
    assert(trypillia_register_native(vm, "trigger_client", 1, nativeTriggerClient, &trigger) == TRYPILLIA_OK);
    std::string listenScript =
        "let srvRes = Socket.listen(" + std::to_string(srvPort) + ");\n"
        "let srv = srvRes.unwrap();\n"
        "trigger_client(" + std::to_string(srvPort) + ");\n"
        "let cli = srv.accept();\n"
        "let req = cli.recv(64).unwrap();\n"
        "cli.send(\"ack:\" + req);\n"
        "cli.close();\n"
        "srv.close();\n"
        "print(\"sock_srv\", req);\n";
    assert(trypillia_eval(vm, listenScript.c_str(), "net_sock_listen.try") == TRYPILLIA_OK);
    trigger.clientThread.join();
    assert(printed.size() == 1 && printed[0] == "sock_srv hello-esp32");
    assert(trigger.clientReceived == "ack:hello-esp32");
    printed.clear();

    // D. POSIX loopback Http.get & Http.post
    uint16_t httpPort = 0;
    int httpSrv = bindLoopbackEphemeral(&httpPort);
    assert(listen(httpSrv, 4) == 0);
    std::thread httpThread([httpSrv]() {
        for (int i = 0; i < 2; ++i)
        {
            int cfd = accept(httpSrv, nullptr, nullptr);
            assert(cfd >= 0);
            std::string req;
            char buf[512];
            while (req.find("\r\n\r\n") == std::string::npos)
            {
                ssize_t n = recv(cfd, buf, sizeof(buf), 0);
                if (n <= 0)
                    break;
                req.append(buf, static_cast<size_t>(n));
            }

            size_t hdrEnd = req.find("\r\n\r\n");
            std::string bodyOut;
            if (req.rfind("GET /ping ", 0) == 0)
            {
                bodyOut = "GET:/ping:ok";
            }
            else if (req.rfind("POST /echo ", 0) == 0)
            {
                std::string headers = req.substr(0, hdrEnd);
                size_t clPos = headers.find("Content-Length: ");
                size_t contentLen = 0;
                if (clPos != std::string::npos)
                    contentLen = static_cast<size_t>(std::atoi(headers.c_str() + clPos + 16));
                std::string reqBody = req.substr(hdrEnd + 4);
                while (reqBody.size() < contentLen)
                {
                    ssize_t n = recv(cfd, buf, sizeof(buf), 0);
                    if (n <= 0)
                        break;
                    reqBody.append(buf, static_cast<size_t>(n));
                }
                bodyOut = "POST:/echo:" + reqBody;
            }
            else
            {
                bodyOut = "unexpected";
            }

            std::string resp = "HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(bodyOut.size()) +
                               "\r\nConnection: close\r\n\r\n" + bodyOut;
            assert(send(cfd, resp.data(), resp.size(), 0) == static_cast<ssize_t>(resp.size()));
            close(cfd);
        }
        close(httpSrv);
    });

    std::string httpScript =
        "let hg = Http.get(\"http://127.0.0.1:" + std::to_string(httpPort) + "/ping\");\n"
        "let body = Json.stringify({\"board\": \"esp32\"});\n"
        "let hp = Http.post(\"http://127.0.0.1:" + std::to_string(httpPort) + "/echo\", body);\n"
        "print(\"http_get\", hg.isOk, hg.unwrap());\n"
        "print(\"http_post\", hp.isOk, hp.unwrap());\n";
    assert(trypillia_eval(vm, httpScript.c_str(), "net_http.try") == TRYPILLIA_OK);
    httpThread.join();
    assert(printed.size() == 2);
    assert(printed[0] == "http_get true GET:/ping:ok");
    assert(printed[1].rfind("http_post true POST:/echo:", 0) == 0);
    assert(printed[1].find("esp32") != std::string::npos);

    trypillia_vm_destroy(vm);
}

static void runWebSocketTests()
{
    uint16_t wsPort = 0;
    int probe = bindLoopbackEphemeral(&wsPort);
    close(probe);

    struct WsClientState
    {
        std::thread thread;
        std::string echoReply;
    } state;

    auto triggerWsClient = [](trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *userData) -> trypillia_val_t {
        assert(argc == 1 && argv[0].type == TRYPILLIA_VAL_NUMBER);
        int port = static_cast<int>(argv[0].as.number);
        auto *st = static_cast<WsClientState *>(userData);
        st->thread = std::thread([port, st]() {
            int cfd = socket(AF_INET, SOCK_STREAM, 0);
            assert(cfd >= 0);
            struct sockaddr_in addr = {};
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(static_cast<uint16_t>(port));
            assert(connect(cfd, reinterpret_cast<struct sockaddr *>(&addr), sizeof(addr)) == 0);

            const char *upgrade =
                "GET /ws HTTP/1.1\r\n"
                "Host: 127.0.0.1\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
                "Sec-WebSocket-Version: 13\r\n\r\n";
            assert(send(cfd, upgrade, std::strlen(upgrade), 0) == static_cast<ssize_t>(std::strlen(upgrade)));

            std::string hs;
            char hbuf[512];
            while (hs.find("\r\n\r\n") == std::string::npos)
            {
                ssize_t n = recv(cfd, hbuf, sizeof(hbuf), 0);
                assert(n > 0);
                hs.append(hbuf, static_cast<size_t>(n));
            }
            assert(hs.find("101 Switching Protocols") != std::string::npos);
            assert(hs.find("Sec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=") != std::string::npos);

            // Send masked RFC 6455 text frame: "esp32-ws" (8 bytes)
            const char *msg = "esp32-ws";
            const uint8_t mask[4] = {0x12, 0x34, 0x56, 0x78};
            uint8_t frame[2 + 4 + 8] = {0x81, static_cast<uint8_t>(0x80 | 8), mask[0], mask[1], mask[2], mask[3]};
            for (int i = 0; i < 8; ++i)
                frame[6 + i] = static_cast<uint8_t>(msg[i]) ^ mask[i % 4];
            assert(send(cfd, frame, sizeof(frame), 0) == static_cast<ssize_t>(sizeof(frame)));

            uint8_t hdr[2] = {0, 0};
            assert(recv(cfd, hdr, 2, MSG_WAITALL) == 2);
            assert((hdr[0] & 0x0F) == 0x1 && (hdr[1] & 0x80) == 0);
            size_t plen = hdr[1] & 0x7F;
            std::string reply(plen, '\0');
            assert(recv(cfd, &reply[0], plen, MSG_WAITALL) == static_cast<ssize_t>(plen));
            st->echoReply = reply;
            close(cfd);
        });
        return trypillia_val_bool(1);
    };

    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);
    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);
    assert(trypillia_register_native(vm, "trigger_ws", 1, +triggerWsClient, &state) == TRYPILLIA_OK);

    std::string wsScript =
        "let srv = WebSocketServer.create(" + std::to_string(wsPort) + ").unwrap();\n"
        "trigger_ws(" + std::to_string(wsPort) + ");\n"
        "let ws = srv.accept().unwrap();\n"
        "let msg = ws.recv().unwrap();\n"
        "ws.send(\"echo:\" + msg);\n"
        "ws.close();\n"
        "print(\"ws_srv\", msg);\n";
    assert(trypillia_eval(vm, wsScript.c_str(), "ws_loopback.try") == TRYPILLIA_OK);
    state.thread.join();
    assert(printed.size() == 1 && printed[0] == "ws_srv esp32-ws");
    assert(state.echoReply == "echo:esp32-ws");
    trypillia_vm_destroy(vm);
}
#endif // !TRYPILLIA_EMBEDDED_NO_COMPILER

#ifdef TRYPILLIA_EMBEDDED_NO_COMPILER
static void runNoCompilerTests()
{
    static const uint8_t kPrecompiledBytecode[280] = {
        0x54, 0x52, 0x59, 0x42, 0x01, 0x08, 0x00, 0x00, 0x00, 0x3c, 0x73, 0x63,
        0x72, 0x69, 0x70, 0x74, 0x3e, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x19, 0x00, 0x00, 0x00, 0x20, 0x00, 0x00, 0x0a, 0x00, 0x01,
        0x09, 0x00, 0x02, 0x00, 0x03, 0x09, 0x00, 0x01, 0x00, 0x04, 0x00, 0x05,
        0x1f, 0x02, 0x1f, 0x02, 0x06, 0x03, 0x30, 0x19, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
        0x00, 0x00, 0x00, 0x06, 0x00, 0x00, 0x00, 0x04, 0x03, 0x00, 0x00, 0x00,
        0x61, 0x64, 0x64, 0x02, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00,
        0x08, 0x00, 0x00, 0x00, 0x07, 0x01, 0x07, 0x02, 0x0f, 0x30, 0x03, 0x30,
        0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x03, 0x03, 0x00, 0x00, 0x00, 0x61, 0x64, 0x64,
        0x03, 0x05, 0x00, 0x00, 0x00, 0x70, 0x72, 0x69, 0x6e, 0x74, 0x03, 0x07,
        0x00, 0x00, 0x00, 0x72, 0x74, 0x5f, 0x6f, 0x6e, 0x6c, 0x79, 0x02, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x33, 0x40, 0x02, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x37, 0x40
    };

    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);
    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);

    // Compiler entry points fail cleanly in runtime-only builds.
    assert(trypillia_eval(vm, "print(1);", "disabled.try") == TRYPILLIA_ERR_COMPILE);
    assert(std::strstr(trypillia_last_error(vm), "TRYPILLIA_EMBEDDED_NO_COMPILER") != nullptr);

    uint8_t *bcOut = nullptr;
    size_t bcSize = 123;
    assert(trypillia_compile_to_bytecode(vm, "print(1);", "disabled.try", &bcOut, &bcSize) == TRYPILLIA_ERR_COMPILE);
    assert(bcOut == nullptr && bcSize == 0);
    assert(std::strstr(trypillia_last_error(vm), "TRYPILLIA_EMBEDDED_NO_COMPILER") != nullptr);

    // Precompiled bytecode executes and defines callable globals.
    assert(trypillia_exec_bytecode(vm, kPrecompiledBytecode, sizeof(kPrecompiledBytecode)) == TRYPILLIA_OK);
    assert(printed.size() == 1 && printed[0] == "rt_only 42");

    trypillia_val_t args[2] = {trypillia_val_number(100), trypillia_val_number(234)};
    trypillia_val_t res = trypillia_val_nil();
    assert(trypillia_call(vm, "add", 2, args, &res) == TRYPILLIA_OK);
    assert(res.type == TRYPILLIA_VAL_NUMBER && res.as.number == 334.0);

    assert(trypillia_set_global(vm, "cfg", trypillia_val_string("ok")) == TRYPILLIA_OK);
    trypillia_val_t g = trypillia_val_nil();
    assert(trypillia_get_global(vm, "cfg", &g) == TRYPILLIA_OK);
    assert(g.type == TRYPILLIA_VAL_STRING && std::strcmp(g.as.string, "ok") == 0);

    trypillia_vm_destroy(vm);
    std::printf("embedded_api_test (no-compiler) passed!\n");
}
#else
static int abortAfterThreeCalls(trypillia_vm_t *vm, void *userData)
{
    (void)vm;
    int *calls = static_cast<int *>(userData);
    return ++(*calls) >= 3;
}

static void runBudgetTests()
{
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);
    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);

    const char *spin = "while (true) { }";

    // Instruction limit stops a runaway loop and the VM stays usable afterwards.
    trypillia_set_instruction_limit(vm, 50000);
    assert(trypillia_eval(vm, spin, "spin_limit.try") == TRYPILLIA_ERR_INSTRUCTION_LIMIT);
    assert(std::strstr(trypillia_last_error(vm), "Instruction limit") != nullptr);
    trypillia_set_instruction_limit(vm, 0);
    assert(trypillia_eval(vm, "print(\"after_limit\");", "ok1.try") == TRYPILLIA_OK);
    assert(printed.back() == "after_limit");

    // A short script fits comfortably inside the budget (counter restarts per run).
    trypillia_set_instruction_limit(vm, 100000);
    for (int i = 0; i < 3; ++i)
        assert(trypillia_eval(vm,
                              "fn work() { let t = 0; for (let k = 0; k < 100; k++) { t = t + k; } return t; } work();",
                              "short.try") == TRYPILLIA_OK);
    trypillia_set_instruction_limit(vm, 0);

    // Step hook can abort execution.
    int hookCalls = 0;
    trypillia_set_step_hook(vm, abortAfterThreeCalls, 64, &hookCalls);
    assert(trypillia_eval(vm, spin, "spin_hook.try") == TRYPILLIA_ERR_INTERRUPTED);
    assert(hookCalls == 3);
    trypillia_set_step_hook(vm, nullptr, 0, nullptr);

    // Interrupt from another thread.
    std::thread interrupter([vm]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        trypillia_interrupt(vm);
    });
    assert(trypillia_eval(vm, spin, "spin_interrupt.try") == TRYPILLIA_ERR_INTERRUPTED);
    interrupter.join();
    assert(std::strstr(trypillia_last_error(vm), "interrupted") != nullptr);

    // An interrupt requested while idle is discarded by the next run.
    trypillia_interrupt(vm);
    assert(trypillia_eval(vm, "print(\"after_idle_interrupt\");", "ok2.try") == TRYPILLIA_OK);
    assert(printed.back() == "after_idle_interrupt");

    trypillia_vm_destroy(vm);
}

static void runMemoryTests()
{
    // A script that keeps everything it allocates is stopped by the memory limit.
    {
        trypillia_vm_t *vm = trypillia_vm_create();
        assert(vm != nullptr);
        trypillia_set_memory_limit(vm, 512 * 1024);
        trypillia_status_t st = trypillia_eval(
            vm, "let hog = []; while (true) { hog.push(\"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\" + \"y\"); }", "hog.try");
        assert(st == TRYPILLIA_ERR_OUT_OF_MEMORY);
        assert(std::strstr(trypillia_last_error(vm), "Out of memory") != nullptr);
        assert(trypillia_heap_estimate(vm) > 0);

        // The VM stays usable: dropping the hog frees the heap again.
        assert(trypillia_eval(vm, "hog = nil;", "drop.try") == TRYPILLIA_OK);
        trypillia_gc_collect(vm);
        assert(trypillia_heap_estimate(vm) < 512 * 1024);
        trypillia_vm_destroy(vm);
    }

    // Garbage is reclaimed instead of tripping the limit.
    {
        trypillia_vm_t *vm = trypillia_vm_create();
        assert(vm != nullptr);
        trypillia_set_memory_limit(vm, 400 * 1024);
        const char *churn = "fn churn() { for (let i = 0; i < 20000; i++) { let s = \"a\" + \"b\"; } return 1; } churn();";
        assert(trypillia_eval(vm, churn, "churn.try") == TRYPILLIA_OK);
        trypillia_vm_destroy(vm);
    }

    // Recursion allocating live objects is also bounded (checked on calls, not only loops).
    {
        trypillia_vm_t *vm = trypillia_vm_create();
        assert(vm != nullptr);
        trypillia_set_memory_limit(vm, 512 * 1024);
        const char *deep = "fn grow(n) { let keep = [n]; return grow(n + 1); } grow(0);";
        trypillia_status_t st = trypillia_eval(vm, deep, "deep.try");
        assert(st == TRYPILLIA_ERR_RUNTIME || st == TRYPILLIA_ERR_OUT_OF_MEMORY);
        trypillia_vm_destroy(vm);
    }

    // File.read honours half of the memory budget.
    {
        const char *path = "/tmp/trypillia_embedded_big_file.txt";
        FILE *fp = std::fopen(path, "wb");
        assert(fp != nullptr);
        std::string blob(300000, 'a');
        std::fwrite(blob.data(), 1, blob.size(), fp);
        std::fclose(fp);

        std::string script = std::string("let f = File.open(\"") + path +
                             "\", \"r\").unwrap(); let r = f.read(); print(\"read_ok\", r.isOk);";

        trypillia_vm_t *limited = trypillia_vm_create();
        std::vector<std::string> out;
        trypillia_set_print_callback(limited, testPrintCallback, &out);
        trypillia_set_memory_limit(limited, 400 * 1024);
        assert(trypillia_eval(limited, script.c_str(), "read_limited.try") == TRYPILLIA_OK);
        assert(out.size() == 1 && out[0] == "read_ok false");
        trypillia_vm_destroy(limited);

        trypillia_vm_t *open = trypillia_vm_create();
        out.clear();
        trypillia_set_print_callback(open, testPrintCallback, &out);
        assert(trypillia_eval(open, script.c_str(), "read_open.try") == TRYPILLIA_OK);
        assert(out.size() == 1 && out[0] == "read_ok true");
        trypillia_vm_destroy(open);
        std::remove(path);
    }
}

static void runErrorTests()
{
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);

    // Runtime errors carry the panic message and a traceback with function, file, and line.
    const char *script = "fn inner() { return 1 + nil; }\nfn outer() { return inner(); }\nouter();";
    assert(trypillia_eval(vm, script, "/some/dir/errors.try") == TRYPILLIA_ERR_RUNTIME);
    std::string err = trypillia_last_error(vm);
    assert(err.find("Panic: Operands must be numbers or strings.") == 0);
    assert(err.find("Traceback (most recent call last):") != std::string::npos);
    assert(err.find("at inner() in errors.try:1") != std::string::npos);
    assert(err.find("at outer() in errors.try:2") != std::string::npos);
    assert(err.find("at <main> in errors.try:3") != std::string::npos);

    // The error text belongs to the run: a successful run clears it, a new failure replaces it.
    assert(trypillia_eval(vm, "print(1);", "fine.try") == TRYPILLIA_OK);
    assert(std::strlen(trypillia_last_error(vm)) == 0);
    assert(trypillia_eval(vm, "let broken = undefinedCall();", "second.try") == TRYPILLIA_ERR_COMPILE);
    assert(std::strlen(trypillia_last_error(vm)) > 0);

    // Errors raised from bytecode execution are described too.
    uint8_t *bc = nullptr;
    size_t bcSize = 0;
    assert(trypillia_compile_to_bytecode(vm, "fn f() { return nil.x; } f();", "bc_err.try", &bc, &bcSize) ==
           TRYPILLIA_OK);
    assert(trypillia_exec_bytecode(vm, bc, bcSize) == TRYPILLIA_ERR_RUNTIME);
    assert(std::string(trypillia_last_error(vm)).find("Panic: ") == 0);
    trypillia_free_bytecode(bc);

    // Halt reasons keep their own status but still report where the script was stopped.
    trypillia_set_instruction_limit(vm, 10000);
    assert(trypillia_eval(vm, "fn spin() { while (true) { } } spin();", "halt.try") ==
           TRYPILLIA_ERR_INSTRUCTION_LIMIT);
    err = trypillia_last_error(vm);
    assert(err.find("Instruction limit exceeded.") != std::string::npos);
    assert(err.find("at spin() in halt.try") != std::string::npos);

    trypillia_vm_destroy(vm);
}

static trypillia_status_t evalOnFreshVm(const char *source, std::vector<std::string> &out)
{
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);
    trypillia_set_print_callback(vm, testPrintCallback, &out);
    trypillia_status_t st = trypillia_eval(vm, source, "forward_ref.try");
    trypillia_vm_destroy(vm);
    return st;
}

static void runForwardReferenceTests()
{
    std::vector<std::string> out;

    // Globals are late bound inside function bodies: a function may call another one declared below it.
    out.clear();
    assert(evalOnFreshVm(R"TRY(
        fn isEven(n) { if (n == 0) return true; return isOdd(n - 1); }
        fn isOdd(n) { if (n == 0) return false; return isEven(n - 1); }
        print("mutual", isEven(10), isOdd(7), isEven(7));
    )TRY",
                         out) == TRYPILLIA_OK);
    assert(out.size() == 1 && out[0] == "mutual true true false");

    // ...and the same for a global variable, a class, a method and a lambda.
    out.clear();
    assert(evalOnFreshVm(R"TRY(
        fn readLater() { return later; }
        class A {
            fn go() { return helper(); }
            fn make() { return B(); }
        }
        let viaLambda = fn() { return lambdaTarget(); };
        fn helper() { return 9; }
        class B { fn v() { return 3; } }
        fn lambdaTarget() { return 4; }
        let later = 5;
        print("late", readLater(), A().go(), A().make().v(), viaLambda());
    )TRY",
                         out) == TRYPILLIA_OK);
    assert(out.size() == 1 && out[0] == "late 5 9 3 4");

    // A deferred reference is still checked once the whole program has been analysed.
    out.clear();
    assert(evalOnFreshVm("fn f() { return nope; }\nprint(1);", out) == TRYPILLIA_ERR_COMPILE);
    assert(evalOnFreshVm("class C { fn m() { return nope(); } }\nprint(1);", out) == TRYPILLIA_ERR_COMPILE);
    assert(evalOnFreshVm("let g = fn() { return nope; };\nprint(1);", out) == TRYPILLIA_ERR_COMPILE);
    assert(out.empty());

    // Straight-line code still has to declare a name before using it.
    assert(evalOnFreshVm("print(early());\nfn early() { return 1; }", out) == TRYPILLIA_ERR_COMPILE);
    assert(evalOnFreshVm("let top = later;\nlet later = 1;", out) == TRYPILLIA_ERR_COMPILE);
    assert(out.empty());

    // A deferred reference is still checked for constness.
    assert(evalOnFreshVm("fn set() { fixed = 2; }\nconst let fixed = 1;\nset();", out) == TRYPILLIA_ERR_COMPILE);
    assert(evalOnFreshVm("fn bump() { fixed++; }\nconst let fixed = 1;\nbump();", out) == TRYPILLIA_ERR_COMPILE);
    assert(out.empty());
}

static void runCallAndGlobalTests()
{
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);

    assert(trypillia_register_native(vm, "echo_greeting", 1, nativeEchoGreeting, nullptr) == TRYPILLIA_OK);

    // Globals set from C are visible to eval and can be read back later.
    assert(trypillia_set_global(vm, "device_name", trypillia_val_string("esp32-s3")) == TRYPILLIA_OK);
    assert(trypillia_set_global(vm, "threshold", trypillia_val_number(42)) == TRYPILLIA_OK);
    assert(trypillia_set_global(vm, "armed", trypillia_val_bool(1)) == TRYPILLIA_OK);

    const char *script = R"(
        let ticks = 0;
        let lastEvent = "";

        fn onTick(step, label = "idle") {
            ticks = ticks + step;
            lastEvent = device_name + ":" + label + ":" + ticks;
            return lastEvent;
        }

        fn checkThreshold(v) {
            return armed && v >= threshold;
        }

        fn crashy() {
            return 1 + nil;
        }

        fn spinFn() {
            while (true) { }
        }
    )";
    assert(trypillia_eval(vm, script, "events.try") == TRYPILLIA_OK);

    // Call with optional default argument omitted and explicitly supplied.
    trypillia_val_t res = trypillia_val_nil();
    trypillia_val_t arg1 = trypillia_val_number(5);
    assert(trypillia_call(vm, "onTick", 1, &arg1, &res) == TRYPILLIA_OK);
    assert(res.type == TRYPILLIA_VAL_STRING && std::strcmp(res.as.string, "esp32-s3:idle:5") == 0);

    trypillia_val_t args2[2] = {trypillia_val_number(3), trypillia_val_string("btn")};
    assert(trypillia_call(vm, "onTick", 2, args2, &res) == TRYPILLIA_OK);
    assert(res.type == TRYPILLIA_VAL_STRING && std::strcmp(res.as.string, "esp32-s3:btn:8") == 0);

    // Read updated globals back from C.
    trypillia_val_t gVal = trypillia_val_nil();
    assert(trypillia_get_global(vm, "ticks", &gVal) == TRYPILLIA_OK);
    assert(gVal.type == TRYPILLIA_VAL_NUMBER && gVal.as.number == 8.0);
    assert(trypillia_get_global(vm, "lastEvent", &gVal) == TRYPILLIA_OK);
    assert(gVal.type == TRYPILLIA_VAL_STRING && std::strcmp(gVal.as.string, "esp32-s3:btn:8") == 0);

    // Update global from C and call boolean helper.
    assert(trypillia_set_global(vm, "threshold", trypillia_val_number(10)) == TRYPILLIA_OK);
    trypillia_val_t v9 = trypillia_val_number(9);
    assert(trypillia_call(vm, "checkThreshold", 1, &v9, &res) == TRYPILLIA_OK);
    assert(res.type == TRYPILLIA_VAL_BOOL && res.as.boolean == 0);
    trypillia_val_t v10 = trypillia_val_number(10);
    assert(trypillia_call(vm, "checkThreshold", 1, &v10, &res) == TRYPILLIA_OK);
    assert(res.type == TRYPILLIA_VAL_BOOL && res.as.boolean == 1);

    // Registered C native can also be invoked via trypillia_call.
    trypillia_val_t natArg = trypillia_val_string("call");
    assert(trypillia_call(vm, "echo_greeting", 1, &natArg, &res) == TRYPILLIA_OK);
    assert(res.type == TRYPILLIA_VAL_STRING && std::strcmp(res.as.string, "hi:call") == 0);

    // Error paths: missing symbol, non-callable, wrong arity, panic traceback, instruction limit.
    assert(trypillia_call(vm, "noSuchFn", 0, nullptr, &res) == TRYPILLIA_ERR_NOT_FOUND);
    assert(trypillia_get_global(vm, "noSuchVar", &gVal) == TRYPILLIA_ERR_NOT_FOUND);
    assert(trypillia_call(vm, "ticks", 0, nullptr, &res) == TRYPILLIA_ERR_RUNTIME);
    assert(trypillia_call(vm, "onTick", 0, nullptr, &res) == TRYPILLIA_ERR_RUNTIME);

    assert(trypillia_call(vm, "crashy", 0, nullptr, &res) == TRYPILLIA_ERR_RUNTIME);
    std::string err = trypillia_last_error(vm);
    assert(err.find("Panic: ") == 0);
    assert(err.find("at crashy() in events.try:") != std::string::npos);

    trypillia_set_instruction_limit(vm, 5000);
    assert(trypillia_call(vm, "spinFn", 0, nullptr, nullptr) == TRYPILLIA_ERR_INSTRUCTION_LIMIT);
    trypillia_set_instruction_limit(vm, 0);

    trypillia_vm_destroy(vm);
}

struct UnwindState
{
    int depth = 0;
    int dtorRuns = 0;
};

static trypillia_val_t nativeRaiiStep(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)argc;
    (void)argv;
    auto *st = static_cast<UnwindState *>(userData);
    struct Guard
    {
        int *dtors;
        std::string scratch;
        ~Guard() { ++(*dtors); }
    } guard{&st->dtorRuns, "raii-frame"};

    st->depth++;
    trypillia_status_t status = trypillia_call(vm, "viaNative", 0, nullptr, nullptr);
    return trypillia_val_number(static_cast<double>(status));
}

static void runStackUnwindTests()
{
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);

    // 1. Real VM value-stack overflow (1024 slots before 256 frames) reports Stack overflow.
    const char *heavyStack = R"(
        fn fillStack(n) {
            let a = n; let b = n; let c = n; let d = n;
            let e = n; let f = n; let g = n; let h = n;
            return fillStack(n + 1) + a + b + c + d + e + f + g + h;
        }
        fillStack(0);
    )";
    assert(trypillia_eval(vm, heavyStack, "heavy.try") == TRYPILLIA_ERR_RUNTIME);
    assert(std::string(trypillia_last_error(vm)).find("Panic: Stack overflow.") == 0);

    // 2. Re-entrant native + script recursion unwinds all C++ RAII frames cleanly on overflow.
    UnwindState st;
    assert(trypillia_register_native(vm, "raii_step", 0, nativeRaiiStep, &st) == TRYPILLIA_OK);
    const char *reentrant = R"(
        fn viaNative() {
            let a = 1; let b = 2; let c = 3; let d = 4;
            let e = 5; let f = 6; let g = 7; let h = 8;
            let r = raii_step();
            return r + a + b + c + d + e + f + g + h;
        }
    )";
    assert(trypillia_eval(vm, reentrant, "reentrant.try") == TRYPILLIA_OK);
    trypillia_val_t out = trypillia_val_nil();
    assert(trypillia_call(vm, "viaNative", 0, nullptr, &out) == TRYPILLIA_OK);
    assert(st.depth > 10);
    assert(st.dtorRuns == st.depth);

    // VM remains intact and usable afterwards.
    assert(trypillia_eval(vm, "let ok = 123;", "after_unwind.try") == TRYPILLIA_OK);
    trypillia_val_t g = trypillia_val_nil();
    assert(trypillia_get_global(vm, "ok", &g) == TRYPILLIA_OK && g.as.number == 123.0);

    trypillia_vm_destroy(vm);
}

static void runMultiVmIsolationTests()
{
    trypillia_vm_t *vmA = trypillia_vm_create();
    trypillia_vm_t *vmB = trypillia_vm_create();
    assert(vmA != nullptr && vmB != nullptr);

    std::vector<std::string> outA;
    std::vector<std::string> outB;
    trypillia_set_print_callback(vmA, testPrintCallback, &outA);
    trypillia_set_print_callback(vmB, testPrintCallback, &outB);

    MockHttpCapture capA;
    trypillia_net_transport_t txA = {};
    txA.http_request = mockHttpRequest;
    txA.user_data = &capA;
    trypillia_set_net_transport(vmA, &txA);

    MockHttpCapture capB;
    trypillia_net_transport_t txB = {};
    txB.http_request = mockHttpRequest;
    txB.user_data = &capB;
    trypillia_set_net_transport(vmB, &txB);

    assert(trypillia_eval(vmA, "let r = Http.get(\"https://a.local/x\"); print(\"A\", r.unwrap());", "a.try") ==
           TRYPILLIA_OK);
    assert(trypillia_eval(vmB, "let r = Http.get(\"https://b.local/y\"); print(\"B\", r.unwrap());", "b.try") ==
           TRYPILLIA_OK);

    assert(outA.size() == 1 && outA[0] == "A mock:GET:https://a.local/x:");
    assert(outB.size() == 1 && outB[0] == "B mock:GET:https://b.local/y:");
    assert(capA.lastUrl == "https://a.local/x");
    assert(capB.lastUrl == "https://b.local/y");

    // Destroying vmA must not clear vmB's print callback or net transport.
    trypillia_vm_destroy(vmA);

    assert(trypillia_eval(vmB, "let r2 = Http.get(\"https://b.local/z\"); print(\"B2\", r2.unwrap());", "b2.try") ==
           TRYPILLIA_OK);
    assert(outB.size() == 2 && outB[1] == "B2 mock:GET:https://b.local/z:");
    assert(capB.lastUrl == "https://b.local/z");

    trypillia_vm_destroy(vmB);
}

static void recordSleepCallback(uint32_t ms, void *userData)
{
    auto *slept = static_cast<std::vector<uint32_t> *>(userData);
    slept->push_back(ms);
}

static void runSleepTests()
{
    // 1. Custom sleep callback intercepts Time.sleep without waiting wall time and is isolated per VM.
    trypillia_vm_t *vmA = trypillia_vm_create();
    trypillia_vm_t *vmB = trypillia_vm_create();
    std::vector<uint32_t> sleptA;
    std::vector<uint32_t> sleptB;
    trypillia_set_sleep_callback(vmA, recordSleepCallback, &sleptA);
    trypillia_set_sleep_callback(vmB, recordSleepCallback, &sleptB);

    auto startHook = std::chrono::steady_clock::now();
    assert(trypillia_eval(vmA, "Time.sleep(250); Time.sleep(50);", "sleep_a.try") == TRYPILLIA_OK);
    assert(trypillia_eval(vmB, "Time.sleep(100);", "sleep_b.try") == TRYPILLIA_OK);
    auto elapsedHookMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - startHook).count();

    assert(sleptA.size() == 2 && sleptA[0] == 250 && sleptA[1] == 50);
    assert(sleptB.size() == 1 && sleptB[0] == 100);
    assert(elapsedHookMs < 150);

    trypillia_vm_destroy(vmA);
    trypillia_vm_destroy(vmB);

    // 2. Default POSIX sleep uses nanosleep (sleeps wall time without spinning CPU).
    trypillia_vm_t *vmDef = trypillia_vm_create();
    auto wallStart = std::chrono::steady_clock::now();
    std::clock_t cpuStart = std::clock();
    assert(trypillia_eval(vmDef, "Time.sleep(30);", "sleep_def.try") == TRYPILLIA_OK);
    std::clock_t cpuEnd = std::clock();
    auto wallMs =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - wallStart).count();
    double cpuMs = (static_cast<double>(cpuEnd - cpuStart) * 1000.0) / CLOCKS_PER_SEC;
    assert(wallMs >= 20);
    assert(cpuMs < 15.0);
    trypillia_vm_destroy(vmDef);
}

struct MockModuleStore
{
    std::map<std::string, std::string> files;
    int loadCount = 0;
};

static int mockModuleLoader(const char *path, const char * /*current_file*/, char **out_source, size_t *out_size,
                            char **out_canonical, char *err_buf, size_t err_cap, void *user_data)
{
    auto *store = static_cast<MockModuleStore *>(user_data);
    std::string key = path ? path : "";
    if (key.size() >= 2 && key[0] == '.' && key[1] == '/')
        key = key.substr(2);
    while (!key.empty() && key.front() == '/')
        key.erase(0, 1);
    if (!store || store->files.find(key) == store->files.end())
    {
        std::snprintf(err_buf, err_cap, "Mock module not found: %s", key.c_str());
        return -1;
    }
    ++store->loadCount;
    const std::string &src = store->files[key];
    char *buf = static_cast<char *>(std::malloc(src.size() + 1));
    assert(buf != nullptr);
    std::memcpy(buf, src.data(), src.size());
    buf[src.size()] = '\0';
    *out_source = buf;
    *out_size = src.size();

    char *canon = static_cast<char *>(std::malloc(key.size() + 2));
    assert(canon != nullptr);
    canon[0] = '/';
    std::memcpy(canon + 1, key.data(), key.size() + 1);
    *out_canonical = canon;
    return 0;
}

static void runModuleAndOopTests()
{
    // 1. Without module loader, import fails cleanly with compile error + last_error.
    {
        trypillia_vm_t *vm = trypillia_vm_create();
        assert(vm != nullptr);
        assert(trypillia_eval(vm, "import \"missing.try\";", "no_loader.try") == TRYPILLIA_ERR_COMPILE);
        assert(std::strstr(trypillia_last_error(vm), "module loader") != nullptr);
        trypillia_vm_destroy(vm);
    }

    // 2. OOP inheritance, transitive imports, `load`, and deduplication via callback.
    MockModuleStore store;
    store.files["base.try"] = R"(
        class Animal {
            let name;
            fn init(n) {
                this.name = n;
            }
            fn speak() {
                return this.name + " sound";
            }
        }
    )";
    store.files["dog.try"] = R"(
        import "base.try";
        class Dog < Animal {
            fn init(n) {
                this.name = n;
            }
            fn speak() {
                return this.name + " barks";
            }
        }
    )";
    store.files["helper.try"] = R"(
        fn doubleVal(x) {
            return x * 2;
        }
    )";
    store.files["counter.try"] = R"(
        let modCounter = 0;
        modCounter = modCounter + 1;
        fn getModCounter() {
            return modCounter;
        }
    )";

    trypillia_vm_t *vm = trypillia_vm_create();
    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);
    trypillia_set_module_loader(vm, mockModuleLoader, &store);

    const char *mainSrc = R"(
        import "dog.try";
        load "helper.try";
        import "counter.try";
        import "./counter.try";
        let a = Animal("creature");
        let d = Dog("sirko");
        print("oop", a.speak(), d.speak(), doubleVal(21), getModCounter());
    )";
    assert(trypillia_eval(vm, mainSrc, "main.try") == TRYPILLIA_OK);
    assert(printed.size() == 1);
    assert(printed[0] == "oop creature sound sirko barks 42 1");

    // 3. Missing module reports loader diagnostic via trypillia_last_error.
    assert(trypillia_eval(vm, "import \"nope.try\";", "bad_imp.try") == TRYPILLIA_ERR_COMPILE);
    assert(std::strstr(trypillia_last_error(vm), "Mock module not found: nope.try") != nullptr);

    // 4. Precompiled bytecode bundles imported modules and runs on a VM with no loader.
    uint8_t *bcData = nullptr;
    size_t bcSize = 0;
    const char *bcSrc = R"(
        import "dog.try";
        let bdog = Dog("bpatron");
        print("bc_oop", bdog.speak());
    )";
    assert(trypillia_compile_to_bytecode(vm, bcSrc, "bundle.try", &bcData, &bcSize) == TRYPILLIA_OK);
    assert(bcData != nullptr && bcSize > 0);
    trypillia_vm_destroy(vm);

    trypillia_vm_t *vmNoLoader = trypillia_vm_create();
    std::vector<std::string> bcPrinted;
    trypillia_set_print_callback(vmNoLoader, testPrintCallback, &bcPrinted);
    assert(trypillia_exec_bytecode(vmNoLoader, bcData, bcSize) == TRYPILLIA_OK);
    assert(bcPrinted.size() == 1 && bcPrinted[0] == "bc_oop bpatron barks");
    trypillia_free_bytecode(bcData);
    trypillia_vm_destroy(vmNoLoader);
}

static trypillia_val_t nativeXorBytes(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *userData)
{
    auto *outBuf = static_cast<std::vector<uint8_t> *>(userData);
    outBuf->clear();
    if (argc != 1 || argv[0].type != TRYPILLIA_VAL_BYTES)
        return trypillia_val_nil();
    for (size_t i = 0; i < argv[0].as.bytes.len; ++i)
    {
        outBuf->push_back(static_cast<uint8_t>(argv[0].as.bytes.data[i] ^ 0x55));
    }
    return trypillia_val_bytes(outBuf->data(), outBuf->size());
}

static void runBytesTests()
{
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);
    std::vector<uint8_t> scratch;
    trypillia_register_native(vm, "xor_bytes", 1, nativeXorBytes, &scratch);

    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);

    const char *src = R"(
        let raw = [0, 127, 255, 16];
        let xored = xor_bytes(raw);
        let empty = xor_bytes([]);
        let notBytes = xor_bytes([256]);
        print("bytes", xored.length(), xored[0], xored[1], xored[2], xored[3], empty.length(), notBytes);
        fn makePacket() {
            return [0, 170, 255];
        }
        let gPkt = [1, 2, 0, 3];
    )";
    assert(trypillia_eval(vm, src, "bytes.try") == TRYPILLIA_OK);
    assert(printed.size() == 1);
    assert(printed[0] == "bytes 4 85 42 170 69 0 nil");

    trypillia_val_t res{};
    assert(trypillia_call(vm, "makePacket", 0, nullptr, &res) == TRYPILLIA_OK);
    assert(res.type == TRYPILLIA_VAL_BYTES && res.as.bytes.len == 3);
    assert(res.as.bytes.data[0] == 0 && res.as.bytes.data[1] == 170 && res.as.bytes.data[2] == 255);

    trypillia_val_t gval{};
    assert(trypillia_get_global(vm, "gPkt", &gval) == TRYPILLIA_OK);
    assert(gval.type == TRYPILLIA_VAL_BYTES && gval.as.bytes.len == 4);
    assert(gval.as.bytes.data[0] == 1 && gval.as.bytes.data[1] == 2 && gval.as.bytes.data[2] == 0 &&
           gval.as.bytes.data[3] == 3);

    const uint8_t inRaw[3] = {0x00, 0x42, 0xff};
    assert(trypillia_set_global(vm, "fromHost", trypillia_val_bytes(inRaw, 3)) == TRYPILLIA_OK);
    assert(trypillia_eval(vm, "print(\"host\", fromHost.length(), fromHost[0], fromHost[1], fromHost[2]);",
                          "bytes2.try") == TRYPILLIA_OK);
    assert(printed.size() == 2 && printed[1] == "host 3 0 66 255");

    trypillia_vm_destroy(vm);
}
#endif // !TRYPILLIA_EMBEDDED_NO_COMPILER

int main()
{
#ifdef TRYPILLIA_EMBEDDED_NO_COMPILER
    runNoCompilerTests();
    return 0;
#else
    // 1. Core language features: closures, recursion, classes, lists, maps, Math, JSON, String, Random, Promise
    trypillia_vm_t *vm = trypillia_vm_create();
    assert(vm != nullptr);

    std::vector<std::string> printed;
    trypillia_set_print_callback(vm, testPrintCallback, &printed);

    GpioSimState gpio;
    assert(trypillia_register_native(vm, "gpio_write", 2, nativeGpioWrite, &gpio) == TRYPILLIA_OK);
    assert(trypillia_register_native(vm, "gpio_read", 1, nativeGpioRead, &gpio) == TRYPILLIA_OK);
    assert(trypillia_register_native(vm, "echo_greeting", 1, nativeEchoGreeting, nullptr) == TRYPILLIA_OK);

    const char *script = R"(
        fn fib(n) {
            if (n <= 1) return n;
            return fib(n - 1) + fib(n - 2);
        }

        fn makeAdder(x) {
            return fn(y) { return x + y; };
        }

        class Counter {
            let val;
            fn init(start) {
                this.val = start;
            }
            fn inc(step) {
                this.val = this.val + step;
                return this.val;
            }
        }

        let add5 = makeAdder(5);
        let c = Counter(10);
        let arr = [1, 2, 3];
        arr.push(4);
        let encoded = Json.stringify({"ok": true, "n": 42});
        let obj = Json.parse(encoded);
        let randVal = Random.int(1, 10);

        gpio_write(2, 1);
        let level = gpio_read(2);

        print("fib", fib(10));
        print("adder", add5(7));
        print("counter", c.inc(5));
        print("math", Math.cos(0));
        print("json", Json.stringify({"sum": arr.length(), "n": obj["n"]}));
        print("gpio", level, echo_greeting("esp32"));
        print("random_valid", randVal >= 1 && randVal <= 10);
    )";

    trypillia_status_t st = trypillia_eval(vm, script, "test_embedded.try");
    if (st != TRYPILLIA_OK)
    {
        std::fprintf(stderr, "Eval failed: %s\n", trypillia_last_error(vm));
        return 1;
    }

    assert(gpio.pins[2] == 1);
    assert(gpio.writes == 1);
    assert(printed.size() == 7);
    assert(printed[0] == "fib 55");
    assert(printed[1] == "adder 12");
    assert(printed[2] == "counter 15");
    assert(printed[3] == "math 1");
    assert(printed[5] == "gpio 1 hi:esp32");
    assert(printed[6] == "random_valid true");
    assert(printed[4].find("\"sum\":4") != std::string::npos || printed[4].find("\"sum\": 4") != std::string::npos);

    // 2. Persistent global state across multiple eval calls
    st = trypillia_eval(vm, "gpio_write(2, 0); print(\"counter2\", c.inc(3));", "eval2.try");
    assert(st == TRYPILLIA_OK);
    assert(gpio.pins[2] == 0);
    assert(gpio.writes == 2);
    assert(printed.back() == "counter2 18");

    // 3. Compile to bytecode and execute in a fresh VM
    uint8_t *bytecode = nullptr;
    size_t bytecodeSize = 0;
    const char *bcSource = R"(
        fn doubleIt(x) { return x * 2; }
        print("bc_result", doubleIt(21));
    )";
    assert(trypillia_compile_to_bytecode(vm, bcSource, "bc.try", &bytecode, &bytecodeSize) == TRYPILLIA_OK);
    assert(bytecode != nullptr && bytecodeSize > 8);

    trypillia_vm_t *vm2 = trypillia_vm_create();
    assert(vm2 != nullptr);
    std::vector<std::string> printed2;
    trypillia_set_print_callback(vm2, testPrintCallback, &printed2);
    assert(trypillia_exec_bytecode(vm2, bytecode, bytecodeSize) == TRYPILLIA_OK);
    assert(printed2.size() == 1 && printed2[0] == "bc_result 42");
    trypillia_free_bytecode(bytecode);
    trypillia_vm_destroy(vm2);

    // 4. Error handling: compile error and runtime stack overflow (no crash)
    assert(trypillia_eval(vm, "let x = unknownSymbol + 1;", "bad.try") == TRYPILLIA_ERR_COMPILE);
    assert(std::strlen(trypillia_last_error(vm)) > 0);

    trypillia_status_t ovSt = trypillia_eval(vm, "fn boom(n) { return boom(n + 1); } boom(0);", "overflow.try");
    assert(ovSt == TRYPILLIA_ERR_RUNTIME);

    // 5. Corrupt bytecode rejection
    const uint8_t badBytes[6] = {'B', 'A', 'D', '0', 1, 0};
    assert(trypillia_exec_bytecode(vm, badBytes, sizeof(badBytes)) == TRYPILLIA_ERR_BYTECODE);

    // 6. GC collection and cleanup
    trypillia_gc_collect(vm);
    assert(trypillia_bytes_allocated(vm) == 0);
    trypillia_vm_destroy(vm);

    runNetTests();

    // 7. Crypto + VFS FS tests
    {
        trypillia_vm_t *cfVm = trypillia_vm_create();
        assert(cfVm != nullptr);
        std::vector<std::string> out;
        trypillia_set_print_callback(cfVm, testPrintCallback, &out);

        const char *cryptoFsScript = R"(
            let sha = Crypto.sha1("abc").unwrap();
            let wsAccept = Crypto.sha1Base64("dGhlIHNhbXBsZSBub25jZQ==258EAFA5-E914-47DA-95CA-C5AB0DC85B11").unwrap();
            let b64 = Crypto.base64Encode("esp32").unwrap();
            print("crypto", sha, wsAccept, b64);

            let path = "/tmp/trypillia_embedded_fs_test.txt";
            let f1 = File.open(path, "w").unwrap();
            f1.write("hello ");
            f1.close();
            let ex1 = File.exists(path);

            let f2 = File.open(path, "a").unwrap();
            f2.write("vfs");
            f2.close();

            let f3 = File.open(path, "r").unwrap();
            let txt = f3.read().unwrap();
            let c1 = f3.close().unwrap();
            let c2 = f3.close().unwrap();
            let rem = File.remove(path);
            let ex2 = File.exists(path);
            print("fs", ex1, txt, c1, c2, rem, ex2);
        )";
        assert(trypillia_eval(cfVm, cryptoFsScript, "crypto_fs.try") == TRYPILLIA_OK);
        assert(out.size() == 2);
        assert(out[0] == "crypto a9993e364706816aba3e25717850c26c9cd0d89d s3pPLMBiTxaQ9kYGzzhZRbK+xOo= ZXNwMzI=");
        assert(out[1] == "fs true hello vfs true true true false");
        trypillia_vm_destroy(cfVm);
    }

    runWebSocketTests();

    // 8. Terminal (UART/stdio ANSI) test
    {
        trypillia_vm_t *termVm = trypillia_vm_create();
        assert(termVm != nullptr);
        std::vector<std::string> out;
        trypillia_set_print_callback(termVm, testPrintCallback, &out);

        const char *termScript = R"(
            Terminal.enableRawMode();
            Terminal.color("green");
            Terminal.reset();
            Terminal.setCursor(1, 1);
            let pos = Terminal.getCursor();
            Terminal.disableRawMode();
            print("cursor", pos[0], pos[1]);
        )";
        assert(trypillia_eval(termVm, termScript, "term.try") == TRYPILLIA_OK);
        assert(out.size() == 1 && out[0] == "cursor 1 1");
        trypillia_vm_destroy(termVm);
    }

    // 9. Cross-platform PikeVM Regex tests
    {
        trypillia_vm_t *reVm = trypillia_vm_create();
        assert(reVm != nullptr);
        std::vector<std::string> out;
        trypillia_set_print_callback(reVm, testPrintCallback, &out);

        const char *reScript = R"TRY(
            let m = Regex.match("(\\d+)-(\\w+)", "pin=12-gpio ok");
            let lazy = Regex.match("a.*?b", "axbyb");
            let rep = Regex.replace("(\\w+)=(\\d+)", "a=1 b=2", "$2:$1");
            let bad = Regex.test("[unclosed", "abc");
            let redos = Regex.test("(a+)+b", "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaac");
            print("re_match", m.length(), m[0], m[1], m[2]);
            print("re_misc", lazy[0], rep, bad, redos);
        )TRY";
        assert(trypillia_eval(reVm, reScript, "regex.try") == TRYPILLIA_OK);
        assert(out.size() == 2);
        assert(out[0] == "re_match 3 12-gpio 12 gpio");
        assert(out[1] == "re_misc axb 1:a 2:b nil false");
        trypillia_vm_destroy(reVm);
    }

    runBudgetTests();
    runMemoryTests();
    runErrorTests();
    runForwardReferenceTests();
    runCallAndGlobalTests();
    runStackUnwindTests();
    runMultiVmIsolationTests();
    runSleepTests();
    runModuleAndOopTests();
    runBytesTests();
#endif

    std::printf("embedded_api_test passed!\n");
    return 0;
}
