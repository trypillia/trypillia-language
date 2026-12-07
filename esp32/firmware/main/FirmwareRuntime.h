#ifndef TRYPILLIA_ESP32_FIRMWARE_RUNTIME_H
#define TRYPILLIA_ESP32_FIRMWARE_RUNTIME_H

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "trypillia_embedded.h"

namespace trypillia::esp32 {

class FirmwareRuntime;

struct FirmwareConfig {
    std::string fsRoot = "/fs";
    size_t maxMemBytes = 256 * 1024;
    uint32_t stepHookInterval = 1024;
    uint32_t bootGuardStableMs = 3000;
    std::string version = "0.1.0";
    std::string chip = "host";

    std::function<void(const char *data, size_t len)> writeSerial;
    std::function<void(uint32_t ms)> delayMs;
    std::function<uint64_t()> uptimeMsFn;
    std::function<void()> rebootFn;
    std::function<void()> yieldHook;
    std::function<void(FirmwareRuntime &)> pollSerial;
    std::function<void(trypillia_vm_t *vm)> registerNatives;
};

class FirmwareRuntime {
public:
    explicit FirmwareRuntime(FirmwareConfig cfg);
    ~FirmwareRuntime();

    FirmwareRuntime(const FirmwareRuntime &) = delete;
    FirmwareRuntime &operator=(const FirmwareRuntime &) = delete;

    // Checks crash-reset flag and .boot_guard, then runs main.tryb or main.try if present.
    // Returns true if autostart executed without triggering safe mode, false otherwise.
    bool bootAndRun(bool wasCrashReset);

    // Feeds incoming UART/serial bytes into the line/raw protocol parser.
    void feedBytes(const uint8_t *data, size_t len);

    // Handles a single protocol command line directly.
    void handleLine(const std::string &line);

    // Thread/ISR-safe request to interrupt the currently executing Trypillia script.
    void requestInterrupt();

    // Runs a file under fsRoot (.tryb executes bytecode; otherwise evaluates source).
    bool runFile(const std::string &name, std::string *errOut = nullptr);

    // Destroys and recreates the embedded VM, re-registering callbacks and HAL natives.
    void resetVm();

    bool isSafeMode() const { return safeMode_; }
    trypillia_vm_t *vm() const { return vm_; }

    static bool isValidFilename(const std::string &name);
    static bool decodeBase64(const std::string &input, std::vector<uint8_t> &out);

private:
    void createVm();
    void destroyVm();
    std::string resolvePath(const std::string &name) const;
    void writeLine(const std::string &s);
    void writeRaw(const char *data, size_t len);

    bool fileExists(const std::string &name) const;
    bool readFileBytes(const std::string &name, std::vector<uint8_t> &out) const;
    bool writeFileBytes(const std::string &name, const uint8_t *data, size_t len, bool append) const;
    bool removeFile(const std::string &name) const;

    void handleInfo();
    void handleDrive(const std::string &args);
    bool recoverDriveRename();
    void pollSerial();
    uint64_t nowMs() const;
    void maybeDisarmBootGuard();
    bool polling_ = false;
    bool bootGuardArmed_ = false;
    uint64_t bootGuardStartMs_ = 0;
    void handleLs();
    void handleCat(const std::string &name);
    void handlePut(const std::string &args);
    void handlePutB64(const std::string &args, bool append);
    void handleRm(const std::string &name);
    void handleRun(const std::string &name);
    void handleEval(const std::string &code);

    static void onPrint(const char *msg, void *userData);
    static void onSleep(uint32_t ms, void *userData);
    static int onStep(trypillia_vm_t *vm, void *userData);
    static int onLoadModule(const char *path, const char *currentFile, char **outSource, size_t *outSize,
                            char **outCanonical, char *errBuf, size_t errCap, void *userData);

    FirmwareConfig cfg_;
    trypillia_vm_t *vm_ = nullptr;
    std::atomic<trypillia_vm_t *> activeVm_{nullptr};
    std::atomic<bool> interruptPending_{false};
    bool safeMode_ = false;

    std::string rxBuffer_;
    std::string rawTargetName_;
    size_t rawExpectedBytes_ = 0;
    std::vector<uint8_t> rawBuffer_;
};

} // namespace trypillia::esp32

#endif // TRYPILLIA_ESP32_FIRMWARE_RUNTIME_H
