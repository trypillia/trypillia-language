#include "EspHal.h"
#include "FirmwareRuntime.h"

#include <algorithm>
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <mutex>
#include <string>
#include <sys/stat.h>
#include <thread>
#include <unistd.h>
#include <vector>

using trypillia::esp32::FirmwareConfig;
using trypillia::esp32::FirmwareRuntime;

namespace {

// Valid 280-byte TRYB bytecode fixture (prints "rt_only 42").
const uint8_t kPrecompiledBytecode[280] = {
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

struct TempDir {
    std::string path;

    TempDir() {
        char tmpl[] = "/tmp/tryp_fw_test_XXXXXX";
        char *res = ::mkdtemp(tmpl);
        assert(res != nullptr);
        path = res;
    }

    ~TempDir() {
        DIR *dir = ::opendir(path.c_str());
        if (dir) {
            while (struct dirent *ent = ::readdir(dir)) {
                if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) {
                    continue;
                }
                std::string full = path + "/" + ent->d_name;
                std::remove(full.c_str());
            }
            ::closedir(dir);
        }
        ::rmdir(path.c_str());
    }
};

std::string encodeBase64(const uint8_t *data, size_t len) {
    static const char kTbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        uint32_t b0 = data[i];
        uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0;
        uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0;
        uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out.push_back(kTbl[(triple >> 18) & 0x3f]);
        out.push_back(kTbl[(triple >> 12) & 0x3f]);
        out.push_back((i + 1 < len) ? kTbl[(triple >> 6) & 0x3f] : '=');
        out.push_back((i + 2 < len) ? kTbl[triple & 0x3f] : '=');
    }
    return out;
}

bool fileExists(const std::string &path) {
    struct stat st{};
    return ::stat(path.c_str(), &st) == 0;
}

void writeRawFile(const std::string &path, const uint8_t *data, size_t len) {
    FILE *fp = std::fopen(path.c_str(), "wb");
    assert(fp != nullptr);
    if (len > 0) {
        assert(std::fwrite(data, 1, len, fp) == len);
    }
    assert(std::fclose(fp) == 0);
}

std::string takeOutput(std::string &buf, std::mutex &mtx) {
    std::lock_guard<std::mutex> lock(mtx);
    std::string res = std::move(buf);
    buf.clear();
    return res;
}

void testUartProtocolAndFiles() {
    TempDir tmp;
    std::mutex outMtx;
    std::string outBuf;
    bool rebootCalled = false;

    FirmwareConfig cfg;
    cfg.fsRoot = tmp.path;
    cfg.version = "1.2.3";
    cfg.chip = "esp32s3";
    cfg.writeSerial = [&](const char *d, size_t len) {
        std::lock_guard<std::mutex> lock(outMtx);
        outBuf.append(d, len);
    };
    cfg.rebootFn = [&]() { rebootCalled = true; };

    FirmwareRuntime rt(cfg);

    rt.handleLine("PING");
    assert(takeOutput(outBuf, outMtx) == "PONG\n");

    rt.handleLine("HELP");
    std::string helpOut = takeOutput(outBuf, outMtx);
    assert(helpOut.find("PUTB64") != std::string::npos);
    assert(helpOut.find("OK\n") != std::string::npos);

    rt.handleLine("INFO");
    std::string infoOut = takeOutput(outBuf, outMtx);
    assert(infoOut.rfind("OK {", 0) == 0);
    assert(infoOut.find("\"version\":\"1.2.3\"") != std::string::npos);
    assert(infoOut.find("\"chip\":\"esp32s3\"") != std::string::npos);
    assert(infoOut.find("\"safe_mode\":false") != std::string::npos);
#ifdef TRYPILLIA_EMBEDDED_NO_COMPILER
    assert(infoOut.find("\"compiler\":false") != std::string::npos);
#else
    assert(infoOut.find("\"compiler\":true") != std::string::npos);
#endif

    // PUTB64 + PUTB64A + CAT + LS + RM
    const std::string part1 = "hello ";
    const std::string part2 = "esp32!";
    rt.handleLine("PUTB64 note.txt " + encodeBase64(reinterpret_cast<const uint8_t *>(part1.data()), part1.size()));
    assert(takeOutput(outBuf, outMtx) == "OK 6\n");

    rt.handleLine("PUTB64A note.txt " + encodeBase64(reinterpret_cast<const uint8_t *>(part2.data()), part2.size()));
    assert(takeOutput(outBuf, outMtx) == "OK 6\n");

    rt.handleLine("CAT note.txt");
    assert(takeOutput(outBuf, outMtx) == "OK 12\nhello esp32!\n");

    // Raw binary PUT including 0x03 byte (must not trigger Ctrl+C while in raw mode)
    const uint8_t rawPayload[5] = {0x00, 0x03, 0x41, 0xff, 0x0a};
    const std::string putCmd = "PUT bin.dat 5\n";
    rt.feedBytes(reinterpret_cast<const uint8_t *>(putCmd.data()), putCmd.size());
    assert(takeOutput(outBuf, outMtx) == "READY\n");

    rt.feedBytes(rawPayload, sizeof(rawPayload));
    assert(takeOutput(outBuf, outMtx) == "OK 5\n");

    rt.handleLine("CAT bin.dat");
    std::string catBin = takeOutput(outBuf, outMtx);
    std::string expectedCat = "OK 5\n" + std::string(reinterpret_cast<const char *>(rawPayload), 5) + "\n";
    assert(catBin == expectedCat);

    rt.handleLine("LS");
    std::string lsOut = takeOutput(outBuf, outMtx);
    assert(lsOut == "bin.dat 5\nnote.txt 12\nOK\n");

    // Path traversal & invalid filename rejection
    rt.handleLine("PUTB64 ../evil AA==");
    assert(takeOutput(outBuf, outMtx) == "ERR invalid_filename\n");
    rt.handleLine("CAT a/b");
    assert(takeOutput(outBuf, outMtx) == "ERR invalid_filename\n");
    rt.handleLine("RM a\\b");
    assert(takeOutput(outBuf, outMtx) == "ERR invalid_filename\n");
    rt.handleLine("PUTB64 .. AA==");
    assert(takeOutput(outBuf, outMtx) == "ERR invalid_filename\n");
    rt.handleLine("PUTB64 . AA==");
    assert(takeOutput(outBuf, outMtx) == "ERR invalid_filename\n");
    rt.handleLine("PUTB64 bad.txt !!!");
    assert(takeOutput(outBuf, outMtx) == "ERR invalid_base64\n");

    rt.handleLine("RM note.txt");
    assert(takeOutput(outBuf, outMtx) == "OK\n");
    rt.handleLine("RM note.txt");
    assert(takeOutput(outBuf, outMtx) == "ERR not_found\n");

    // GC and RESET
    rt.handleLine("GC");
    assert(takeOutput(outBuf, outMtx).rfind("OK ", 0) == 0);

    rt.handleLine("RESET");
    assert(takeOutput(outBuf, outMtx) == "OK\n");
    assert(!rebootCalled);

    rt.handleLine("RESET HARD");
    assert(takeOutput(outBuf, outMtx) == "OK\n");
    assert(rebootCalled);

    rt.handleLine("NO_SUCH_CMD");
    assert(takeOutput(outBuf, outMtx) == "ERR unknown_command\n");
}

void testAutostartAndSafeMode() {
    TempDir tmp;
    std::mutex outMtx;
    std::string outBuf;

    auto makeCfg = [&]() {
        FirmwareConfig cfg;
        cfg.fsRoot = tmp.path;
        cfg.writeSerial = [&](const char *d, size_t len) {
            std::lock_guard<std::mutex> lock(outMtx);
            outBuf.append(d, len);
        };
        return cfg;
    };

    // 1. Precompiled main.tryb autostart + precedence over main.try
    writeRawFile(tmp.path + "/main.tryb", kPrecompiledBytecode, sizeof(kPrecompiledBytecode));
    const std::string badSource = "print(\"should_not_run\");";
    writeRawFile(tmp.path + "/main.try",
                 reinterpret_cast<const uint8_t *>(badSource.data()),
                 badSource.size());

    {
        FirmwareRuntime rt(makeCfg());
        bool ok = rt.bootAndRun(false);
        assert(ok);
        assert(!rt.isSafeMode());
        assert(!fileExists(tmp.path + "/.boot_guard"));
        std::string out = takeOutput(outBuf, outMtx);
        assert(out.find("rt_only 42") != std::string::npos);
        assert(out.find("should_not_run") == std::string::npos);
    }

    // 2. Pre-existing .boot_guard triggers safe mode and removes guard
    const uint8_t guard = '1';
    writeRawFile(tmp.path + "/.boot_guard", &guard, 1);
    {
        FirmwareRuntime rt(makeCfg());
        bool ok = rt.bootAndRun(false);
        assert(!ok);
        assert(rt.isSafeMode());
        assert(!fileExists(tmp.path + "/.boot_guard"));
        std::string out = takeOutput(outBuf, outMtx);
        assert(out.find("WARN safe_mode_active") != std::string::npos);
        assert(out.find("rt_only") == std::string::npos);
    }

    // 3. Crash reset triggers safe mode cleanly
    {
        FirmwareRuntime rt(makeCfg());
        bool ok = rt.bootAndRun(true);
        assert(!ok);
        assert(rt.isSafeMode());
        std::string out = takeOutput(outBuf, outMtx);
        assert(out.find("WARN safe_mode_active") != std::string::npos);
        assert(out.find("rt_only") == std::string::npos);
    }
}

void testEvalAndRun() {
    TempDir tmp;
    std::mutex outMtx;
    std::string outBuf;

    FirmwareConfig cfg;
    cfg.fsRoot = tmp.path;
    cfg.stepHookInterval = 128;
    cfg.writeSerial = [&](const char *d, size_t len) {
        std::lock_guard<std::mutex> lock(outMtx);
        outBuf.append(d, len);
    };

    FirmwareRuntime rt(cfg);

    // Bytecode upload + RUN works in both full and NO_COMPILER builds.
    std::string b64 = encodeBase64(kPrecompiledBytecode, sizeof(kPrecompiledBytecode));
    rt.handleLine("PUTB64 app.tryb " + b64);
    assert(takeOutput(outBuf, outMtx) == "OK 280\n");

    rt.handleLine("RUN app.tryb");
    std::string runOut = takeOutput(outBuf, outMtx);
    assert(runOut.find("rt_only 42") != std::string::npos);
    assert(runOut.find("OK\n") != std::string::npos);

#ifdef TRYPILLIA_EMBEDDED_NO_COMPILER
    rt.handleLine("EVAL print(123);");
    std::string evalErr = takeOutput(outBuf, outMtx);
    assert(evalErr.rfind("ERR ", 0) == 0);
#else
    rt.handleLine("EVAL let a = 21; print(a * 2);");
    std::string evalOut = takeOutput(outBuf, outMtx);
    assert(evalOut.find("42") != std::string::npos);
    assert(evalOut.find("OK\n") != std::string::npos);

    // Persistent state across EVAL calls until soft RESET
    rt.handleLine("EVAL print(a + 1);");
    assert(takeOutput(outBuf, outMtx).find("22") != std::string::npos);

    rt.handleLine("RESET");
    assert(takeOutput(outBuf, outMtx) == "OK\n");
    rt.handleLine("EVAL print(a);");
    assert(takeOutput(outBuf, outMtx).rfind("ERR ", 0) == 0);

    // main.try source autostart
    std::remove((tmp.path + "/main.tryb").c_str());
    const std::string src = "print(\"from_source\");";
    writeRawFile(tmp.path + "/main.try", reinterpret_cast<const uint8_t *>(src.data()), src.size());
    assert(rt.bootAndRun(false));
    assert(takeOutput(outBuf, outMtx).find("from_source") != std::string::npos);

    // 0x03 Ctrl+C interrupt from another thread
    std::thread interrupter([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
        const uint8_t ctrlC = 0x03;
        rt.feedBytes(&ctrlC, 1);
    });
    rt.handleLine("EVAL while (true) { let x = 1; }");
    interrupter.join();
    std::string intOut = takeOutput(outBuf, outMtx);
    assert(intOut.find("ERR") != std::string::npos);
    assert(intOut.find("interrupted") != std::string::npos);
#endif
}

void testDriveWhileRunning() {
    TempDir tmp;
    std::string output;
    FirmwareConfig cfg;
    cfg.fsRoot = tmp.path;
    cfg.stepHookInterval = 1;
    cfg.writeSerial = [&](const char *data, size_t size) { output.append(data, size); };
    unsigned polls = 0;
    cfg.pollSerial = [&](FirmwareRuntime &rt) {
        if (++polls == 2) {
            rt.handleLine("FS1 aa create 612062");
            rt.handleLine("FS1 ab write 612062 2 ff030a");
            rt.handleLine("FS1 ac read 612062 0 5");
            rt.handleLine("FS1 ad rename 612062 612062");
            rt.handleLine("RESET");
        }
        if (polls == 20) rt.requestInterrupt();
    };
    FirmwareRuntime rt(cfg);
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
    rt.handleLine("EVAL while (true) { }");
    assert(output.find("@FS1 ac OK 0000ff030a\n") != std::string::npos);
    assert(output.find("ERR busy\n") != std::string::npos);
    assert(polls >= 20);
#else
    rt.handleLine("FS1 aa create 612062");
#endif
    auto command = [&](const char *args) {
        output.clear();
        rt.handleLine(std::string("FS1 f0 ") + args);
        return output;
    };
    assert(command("create 78") == "@FS1 f0 OK\n");
    assert(command("rename 612062 78") == "@FS1 f0 OK\n");
    assert(command("truncate 78 12") == "@FS1 f0 OK\n");
    assert(command("mtime 78 1700000000") == "@FS1 f0 OK\n");
    assert(command("stat 78") == "@FS1 f0 OK 12 1700000000\n");
    assert(command("truncate 78 1") == "@FS1 f0 OK\n");
    assert(command("list") == "@FS1 f0 ENTRY 78\n@FS1 f0 OK\n");
    assert(command("remove 2e626f6f745f6775617264") == "@FS1 f0 EINVAL\n");
    assert(command("write 78 0 0x") == "@FS1 f0 EINVAL\n");
    assert(command("remove 78") == "@FS1 f0 OK\n");
    assert(command("stat 78") == "@FS1 f0 ENOENT\n");
}

void testHalBindings() {
    trypillia::esp32::resetMockHal();
    auto &hal = trypillia::esp32::mockHalState();
    hal.adcValues[3] = 2048;

    TempDir tmp;
    std::mutex outMtx;
    std::string outBuf;

    FirmwareConfig cfg;
    cfg.fsRoot = tmp.path;
    cfg.writeSerial = [&](const char *d, size_t len) {
        std::lock_guard<std::mutex> lock(outMtx);
        outBuf.append(d, len);
    };
    cfg.registerNatives = &trypillia::esp32::registerEspHal;

    FirmwareRuntime rt(cfg);
    assert(rt.vm() != nullptr);

#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
    const std::string script =
        "EVAL "
        "gpio_mode(2, 1); "
        "gpio_write(2, 1); "
        "let lv = gpio_read(2); "
        "pwm_setup(0, 18, 5000, 8); "
        "pwm_duty(0, 128); "
        "let adc = adc_read(3); "
        "i2c_init(21, 22, 100000); "
        "i2c_write_reg(60, 1, 171); "
        "let regv = i2c_read_reg(60, 1); "
        "let w = wifi_connect(\"LabNet\", \"secret\"); "
        "let ws = wifi_status(); "
        "let wip = wifi_ip(); "
        "let heap = sys_free_heap(); "
        "let up = sys_uptime_ms(); "
        "sys_deep_sleep_ms(500); "
        "sys_reboot(); "
        "print(lv); print(adc); print(regv); print(w); print(ws); print(wip); "
        "if (heap > 0 && up >= 0) { print(\"sys_ok\"); } "
        "pwm_stop(0); wifi_disconnect();";

    rt.handleLine(script);
    std::string out = takeOutput(outBuf, outMtx);
    assert(out.find("OK\n") != std::string::npos);
    assert(out.find("1\n") != std::string::npos);
    assert(out.find("2048\n") != std::string::npos);
    assert(out.find("171\n") != std::string::npos);
    assert(out.find("192.168.4.2\n") != std::string::npos);
    assert(out.find("sys_ok\n") != std::string::npos);

    assert(hal.gpioModes[2] == 1);
    assert(hal.gpioLevels[2] == 1);
    assert(!hal.pwmActive[0]);
    assert(hal.pwmPin[0] == 18);
    assert(hal.pwmFreq[0] == 5000);
    assert(hal.i2cInitialized);
    assert(hal.wifiStatus == 0);
    assert(hal.rebootCount == 1);
    assert(hal.lastDeepSleepMs == 500);
#endif
}

void testFileModulesAndOop() {
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
    trypillia::esp32::resetMockHal();
    auto &hal = trypillia::esp32::mockHalState();
    hal.adcValues[3] = 1000;

    TempDir tmp;
    std::mutex outMtx;
    std::string outBuf;

    FirmwareConfig cfg;
    cfg.fsRoot = tmp.path;
    cfg.writeSerial = [&](const char *d, size_t len) {
        std::lock_guard<std::mutex> lock(outMtx);
        outBuf.append(d, len);
    };
    cfg.registerNatives = &trypillia::esp32::registerEspHal;

    FirmwareRuntime rt(cfg);

    const std::string sensorSrc =
        "class Sensor {\n"
        "    let ch;\n"
        "    fn init(channel) {\n"
        "        this.ch = channel;\n"
        "    }\n"
        "    fn readScaled() {\n"
        "        return adc_read(this.ch) * 2;\n"
        "    }\n"
        "}\n";
    const std::string mainSrc =
        "import \"sensor.try\";\n"
        "let s = Sensor(3);\n"
        "print(s.readScaled());\n";

    rt.handleLine("PUTB64 sensor.try " +
                  encodeBase64(reinterpret_cast<const uint8_t *>(sensorSrc.data()), sensorSrc.size()));
    assert(takeOutput(outBuf, outMtx).rfind("OK ", 0) == 0);

    rt.handleLine("PUTB64 main.try " +
                  encodeBase64(reinterpret_cast<const uint8_t *>(mainSrc.data()), mainSrc.size()));
    assert(takeOutput(outBuf, outMtx).rfind("OK ", 0) == 0);

    // 1. Autostart main.try importing sensor.try (OOP + HAL)
    assert(rt.bootAndRun(false));
    assert(takeOutput(outBuf, outMtx).find("2000") != std::string::npos);

    // 2. EVAL also resolves imports from SPIFFS root
    hal.adcValues[3] = 1250;
    rt.handleLine("EVAL import \"sensor.try\"; let s2 = Sensor(3); print(s2.readScaled());");
    std::string evalOut = takeOutput(outBuf, outMtx);
    assert(evalOut.find("2500") != std::string::npos);
    assert(evalOut.find("OK\n") != std::string::npos);

    // 3. Path traversal & internal guard files blocked in module loader
    rt.handleLine("EVAL import \"../escape.try\";");
    assert(takeOutput(outBuf, outMtx).rfind("ERR ", 0) == 0);
    rt.handleLine("EVAL import \".boot_guard\";");
    assert(takeOutput(outBuf, outMtx).rfind("ERR ", 0) == 0);
#endif
}

void testExtendedHalBindings() {
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
    trypillia::esp32::resetMockHal();
    auto &hal = trypillia::esp32::mockHalState();
    hal.i2cProbeAddrs = {0x3c, 0x76};
    hal.i2cReadData[0x3c] = {0x00, 0xaa, 0xff};
    hal.uartRxBuf[1] = {'O', 'K', '\n', 0x00, 0x7f};
    hal.spiNextRx = {0x11, 0x00, 0x99};

    TempDir tmp;
    std::mutex outMtx;
    std::string outBuf;

    FirmwareConfig cfg;
    cfg.fsRoot = tmp.path;
    cfg.writeSerial = [&](const char *d, size_t len) {
        std::lock_guard<std::mutex> lock(outMtx);
        outBuf.append(d, len);
    };
    cfg.registerNatives = &trypillia::esp32::registerEspHal;

    FirmwareRuntime rt(cfg);

    const std::string script =
        "EVAL "
        "i2c_init(21, 22, 400000); "
        "let devs = i2c_scan(); "
        "i2c_write_bytes(60, [0, 174, 255]); "
        "let ib = i2c_read_bytes(60, 3); "
        "uart_init(1, 17, 16, 9600); "
        "uart_write(1, \"AT\\n\"); "
        "uart_write(1, [0, 255]); "
        "let ur = uart_read(1, 3, 10); "
        "let urb = uart_read_bytes(1, 2, 10); "
        "uart_deinit(1); "
        "spi_init(23, 19, 18, 5, 1000000); "
        "let sp = spi_transfer([159, 0, 255]); "
        "spi_deinit(); "
        "neopixel_init(4, 2); "
        "neopixel_set(0, 10, 20, 30); "
        "neopixel_set(1, 255, 0, 128); "
        "neopixel_show(); "
        "nvs_set_str(\"ssid\", \"TryNet\"); "
        "nvs_set_int(\"boot\", 7); "
        "let ns = nvs_get_str(\"ssid\"); "
        "let ni = nvs_get_int(\"boot\"); "
        "let er = nvs_erase(\"boot\"); "
        "let niAfter = nvs_get_int(\"boot\"); "
        "dac_write(0, 200); "
        "gpio_irq_attach(14, 2); "
        "print(devs.length(), devs[0], devs[1], ib[0], ib[1], ib[2]); "
        "print(ur, urb.length(), urb[0], urb[1]); "
        "print(sp[0], sp[1], sp[2], ns, ni, er, niAfter);";

    rt.handleLine(script);
    std::string out = takeOutput(outBuf, outMtx);
    assert(out.find("OK\n") != std::string::npos);
    assert(out.find("2 60 118 0 170 255\n") != std::string::npos);
    assert(out.find("OK\n 2 0 127\n") != std::string::npos);
    assert(out.find("17 0 153 TryNet 7 true nil\n") != std::string::npos);

    // GPIO IRQ queue push & poll + detach + NeoPixel clear
    trypillia::esp32::mockPushGpioIrq(14);
    trypillia::esp32::mockPushGpioIrq(14);
    rt.handleLine("EVAL print(gpio_irq_poll(), gpio_irq_poll(), gpio_irq_poll()); gpio_irq_detach(14); neopixel_clear();");
    std::string irqOut = takeOutput(outBuf, outMtx);
    assert(irqOut.find("14 14 -1\n") != std::string::npos);
    assert(irqOut.find("OK\n") != std::string::npos);

    assert((hal.i2cLastWritten[0x3c] == std::vector<uint8_t>{0x00, 0xae, 0xff}));
    assert(!hal.uartActive[1]);
    assert((hal.uartTxBuf[1] == std::vector<uint8_t>{'A', 'T', '\n', 0x00, 0xff}));
    assert(!hal.spiInitialized);
    assert((hal.spiLastTx == std::vector<uint8_t>{159, 0, 255}));
    assert(hal.neoShowCount == 1);
    assert(hal.neoPixels[0] == 0 && hal.neoPixels[3] == 0);
    assert(hal.dacValues[0] == 200);
    assert(hal.irqEdges[14] == 0);
#endif
}

void testBootGuardDisarmDuringLoop() {
#ifndef TRYPILLIA_EMBEDDED_NO_COMPILER
    TempDir tmp;
    std::mutex outMtx;
    std::string outBuf;
    std::atomic<uint64_t> fakeClockMs{1000};

    const std::string loopSrc =
        "let ticks = 0;\n"
        "while (true) {\n"
        "    ticks = ticks + 1;\n"
        "    Time.sleep(100);\n"
        "}\n";
    writeRawFile(tmp.path + "/main.try", reinterpret_cast<const uint8_t *>(loopSrc.data()), loopSrc.size());

    auto makeCfg = [&]() {
        FirmwareConfig cfg;
        cfg.fsRoot = tmp.path;
        cfg.stepHookInterval = 32;
        cfg.bootGuardStableMs = 300;
        cfg.uptimeMsFn = [&]() { return fakeClockMs.load(std::memory_order_acquire); };
        cfg.delayMs = [&](uint32_t ms) {
            fakeClockMs.fetch_add(ms, std::memory_order_acq_rel);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        };
        cfg.writeSerial = [&](const char *d, size_t len) {
            std::lock_guard<std::mutex> lock(outMtx);
            outBuf.append(d, len);
        };
        return cfg;
    };

    {
        FirmwareRuntime rt(makeCfg());
        std::thread interrupter([&]() {
            for (int i = 0; i < 40; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (fakeClockMs >= 1500 && !fileExists(tmp.path + "/.boot_guard")) {
                    break;
                }
            }
            // .boot_guard must already be disarmed while the infinite loop is still running!
            assert(!fileExists(tmp.path + "/.boot_guard"));
            const uint8_t ctrlC = 0x03;
            rt.feedBytes(&ctrlC, 1);
        });
        rt.bootAndRun(false);
        interrupter.join();
    }

    // Subsequent power-on must run normally without triggering safe mode.
    {
        FirmwareRuntime rt2(makeCfg());
        std::thread stopper([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            const uint8_t ctrlC = 0x03;
            rt2.feedBytes(&ctrlC, 1);
        });
        rt2.bootAndRun(false);
        stopper.join();
        assert(!rt2.isSafeMode());
        assert(takeOutput(outBuf, outMtx).find("WARN safe_mode_active") == std::string::npos);
    }
#endif
}

} // namespace

int main() {
    testUartProtocolAndFiles();
    testAutostartAndSafeMode();
    testEvalAndRun();
    testHalBindings();
    testDriveWhileRunning();
    testFileModulesAndOop();
    testExtendedHalBindings();
    testBootGuardDisarmDuringLoop();
    std::printf("esp32_firmware_test: ALL PASSED\n");
    return 0;
}
