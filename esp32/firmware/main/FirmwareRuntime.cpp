#include "FirmwareRuntime.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <sstream>
#include <sys/stat.h>

namespace trypillia::esp32 {

namespace {

constexpr const char *kBootGuardFile = ".boot_guard";
constexpr size_t kMaxLineBytes = 64 * 1024;
constexpr size_t kMaxUploadBytes = 1024 * 1024;

std::string trimCopy(const std::string &s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

bool endsWith(const std::string &s, const char *suffix) {
    size_t slen = std::strlen(suffix);
    return s.size() >= slen && s.compare(s.size() - slen, slen, suffix) == 0;
}

int b64Value(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

} // namespace

FirmwareRuntime::FirmwareRuntime(FirmwareConfig cfg) : cfg_(std::move(cfg)) {
    while (cfg_.fsRoot.size() > 1 && cfg_.fsRoot.back() == '/') {
        cfg_.fsRoot.pop_back();
    }
    recoverDriveRename();
    createVm();
}

FirmwareRuntime::~FirmwareRuntime() {
    destroyVm();
}

void FirmwareRuntime::createVm() {
    vm_ = trypillia_vm_create();
    if (!vm_) {
        return;
    }
    trypillia_set_print_callback(vm_, &FirmwareRuntime::onPrint, this);
    trypillia_set_sleep_callback(vm_, &FirmwareRuntime::onSleep, this);
    trypillia_set_module_loader(vm_, &FirmwareRuntime::onLoadModule, this);
    if (cfg_.stepHookInterval > 0) {
        trypillia_set_step_hook(vm_, &FirmwareRuntime::onStep, cfg_.stepHookInterval, this);
    }
    if (cfg_.maxMemBytes > 0) {
        trypillia_set_memory_limit(vm_, cfg_.maxMemBytes);
    }
    if (cfg_.registerNatives) {
        cfg_.registerNatives(vm_);
    }
    activeVm_.store(vm_, std::memory_order_release);
}

void FirmwareRuntime::destroyVm() {
    activeVm_.store(nullptr, std::memory_order_release);
    if (vm_) {
        trypillia_vm_destroy(vm_);
        vm_ = nullptr;
    }
}

void FirmwareRuntime::resetVm() {
    interruptPending_.store(false, std::memory_order_release);
    destroyVm();
    createVm();
}

void FirmwareRuntime::requestInterrupt() {
    interruptPending_.store(true, std::memory_order_release);
    trypillia_vm_t *vm = activeVm_.load(std::memory_order_acquire);
    if (vm) {
        trypillia_interrupt(vm);
    }
}

void FirmwareRuntime::onPrint(const char *msg, void *userData) {
    auto *self = static_cast<FirmwareRuntime *>(userData);
    if (self && msg) {
        self->writeLine(msg);
    }
}

void FirmwareRuntime::onSleep(uint32_t ms, void *userData) {
    auto *self = static_cast<FirmwareRuntime *>(userData);
    if (!self) {
        return;
    }
    self->maybeDisarmBootGuard();
    if (!self->cfg_.delayMs) {
        return;
    }
    if (!self->cfg_.pollSerial) {
        self->cfg_.delayMs(ms);
        self->maybeDisarmBootGuard();
        return;
    }
    while (ms > 0) {
        uint32_t slice = std::min<uint32_t>(ms, 20);
        self->cfg_.delayMs(slice);
        ms -= slice;
        self->pollSerial();
        self->maybeDisarmBootGuard();
        if (self->interruptPending_.load(std::memory_order_acquire)) break;
    }
}

int FirmwareRuntime::onStep(trypillia_vm_t *vm, void *userData) {
    (void)vm;
    auto *self = static_cast<FirmwareRuntime *>(userData);
    if (!self) {
        return 0;
    }
    self->maybeDisarmBootGuard();
    self->pollSerial();
    if (self->interruptPending_.exchange(false, std::memory_order_acq_rel)) {
        return 1;
    }
    if (self->cfg_.yieldHook) {
        self->cfg_.yieldHook();
    }
    return 0;
}

uint64_t FirmwareRuntime::nowMs() const {
    if (cfg_.uptimeMsFn) {
        return cfg_.uptimeMsFn();
    }
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

void FirmwareRuntime::maybeDisarmBootGuard() {
    if (bootGuardArmed_ && (nowMs() - bootGuardStartMs_) >= cfg_.bootGuardStableMs) {
        removeFile(kBootGuardFile);
        bootGuardArmed_ = false;
    }
}

void FirmwareRuntime::pollSerial() {
    if (cfg_.pollSerial) {
        polling_ = true;
        cfg_.pollSerial(*this);
        polling_ = false;
    }
}

int FirmwareRuntime::onLoadModule(const char *path, const char *currentFile, char **outSource, size_t *outSize,
                                  char **outCanonical, char *errBuf, size_t errCap, void *userData) {
    (void)currentFile;
    auto writeErr = [&](const std::string &msg) {
        if (errBuf && errCap > 0) {
            std::snprintf(errBuf, errCap, "%s", msg.c_str());
        }
    };

    auto *self = static_cast<FirmwareRuntime *>(userData);
    if (!self || !path || !outSource || !outSize) {
        writeErr("invalid module loader arguments");
        return -1;
    }

    std::string rel(path);
    const std::string rootPrefix = self->cfg_.fsRoot + "/";
    if (rel.compare(0, rootPrefix.size(), rootPrefix) == 0) {
        rel.erase(0, rootPrefix.size());
    }
    while (rel.compare(0, 2, "./") == 0) {
        rel.erase(0, 2);
    }
    while (!rel.empty() && rel.front() == '/') {
        rel.erase(0, 1);
    }

    if (!isValidFilename(rel) || rel == kBootGuardFile || rel == ".drive..old" || rel == ".drive..dest") {
        writeErr("invalid module path: " + std::string(path));
        return -1;
    }

    std::vector<uint8_t> bytes;
    if (!self->readFileBytes(rel, bytes)) {
        writeErr("module not found: " + rel);
        return -1;
    }

    char *srcBuf = static_cast<char *>(std::malloc(bytes.size() + 1));
    if (!srcBuf) {
        writeErr("out of memory");
        return -1;
    }
    if (!bytes.empty()) {
        std::memcpy(srcBuf, bytes.data(), bytes.size());
    }
    srcBuf[bytes.size()] = '\0';
    *outSource = srcBuf;
    *outSize = bytes.size();

    if (outCanonical) {
        std::string canonical = self->resolvePath(rel);
        char *canonBuf = static_cast<char *>(std::malloc(canonical.size() + 1));
        if (canonBuf) {
            std::memcpy(canonBuf, canonical.c_str(), canonical.size() + 1);
            *outCanonical = canonBuf;
        }
    }
    return 0;
}

void FirmwareRuntime::writeRaw(const char *data, size_t len) {
    if (cfg_.writeSerial && data && len > 0) {
        cfg_.writeSerial(data, len);
    }
}

void FirmwareRuntime::writeLine(const std::string &s) {
    if (!cfg_.writeSerial) {
        return;
    }
    std::string line = s + "\n";
    cfg_.writeSerial(line.data(), line.size());
}

bool FirmwareRuntime::isValidFilename(const std::string &name) {
    if (name.empty() || name.size() > 64) {
        return false;
    }
    if (name == "." || name == "..") {
        return false;
    }
    if (name.find("..") != std::string::npos) {
        return false;
    }
    for (unsigned char c : name) {
        if (c == '/' || c == '\\' || c < 0x20 || c == 0x7f) {
            return false;
        }
    }
    return true;
}

bool FirmwareRuntime::decodeBase64(const std::string &input, std::vector<uint8_t> &out) {
    out.clear();
    if (input.empty()) {
        return true;
    }
    if (input.size() % 4 != 0) {
        return false;
    }
    out.reserve((input.size() / 4) * 3);
    for (size_t i = 0; i < input.size(); i += 4) {
        unsigned char c0 = static_cast<unsigned char>(input[i]);
        unsigned char c1 = static_cast<unsigned char>(input[i + 1]);
        unsigned char c2 = static_cast<unsigned char>(input[i + 2]);
        unsigned char c3 = static_cast<unsigned char>(input[i + 3]);

        int v0 = b64Value(c0);
        int v1 = b64Value(c1);
        if (v0 < 0 || v1 < 0) {
            out.clear();
            return false;
        }
        bool pad2 = (c2 == '=');
        bool pad3 = (c3 == '=');
        if (pad2 && !pad3) {
            out.clear();
            return false;
        }
        if ((pad2 || pad3) && (i + 4 != input.size())) {
            out.clear();
            return false;
        }
        int v2 = pad2 ? 0 : b64Value(c2);
        int v3 = pad3 ? 0 : b64Value(c3);
        if ((!pad2 && v2 < 0) || (!pad3 && v3 < 0)) {
            out.clear();
            return false;
        }

        uint32_t triple = (static_cast<uint32_t>(v0) << 18) |
                          (static_cast<uint32_t>(v1) << 12) |
                          (static_cast<uint32_t>(v2) << 6) |
                          static_cast<uint32_t>(v3);
        out.push_back(static_cast<uint8_t>((triple >> 16) & 0xff));
        if (!pad2) {
            out.push_back(static_cast<uint8_t>((triple >> 8) & 0xff));
        }
        if (!pad3) {
            out.push_back(static_cast<uint8_t>(triple & 0xff));
        }
    }
    return true;
}

std::string FirmwareRuntime::resolvePath(const std::string &name) const {
    return cfg_.fsRoot + "/" + name;
}

bool FirmwareRuntime::fileExists(const std::string &name) const {
    struct stat st{};
    return ::stat(resolvePath(name).c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

bool FirmwareRuntime::readFileBytes(const std::string &name, std::vector<uint8_t> &out) const {
    out.clear();
    FILE *fp = std::fopen(resolvePath(name).c_str(), "rb");
    if (!fp) {
        return false;
    }
    if (std::fseek(fp, 0, SEEK_END) != 0) {
        std::fclose(fp);
        return false;
    }
    long sz = std::ftell(fp);
    if (sz < 0) {
        std::fclose(fp);
        return false;
    }
    std::rewind(fp);
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        size_t n = std::fread(out.data(), 1, static_cast<size_t>(sz), fp);
        if (n != static_cast<size_t>(sz)) {
            std::fclose(fp);
            out.clear();
            return false;
        }
    }
    std::fclose(fp);
    return true;
}

bool FirmwareRuntime::writeFileBytes(const std::string &name, const uint8_t *data, size_t len, bool append) const {
    FILE *fp = std::fopen(resolvePath(name).c_str(), append ? "ab" : "wb");
    if (!fp) {
        return false;
    }
    if (len > 0 && data) {
        size_t n = std::fwrite(data, 1, len, fp);
        if (n != len) {
            std::fclose(fp);
            return false;
        }
    }
    return std::fclose(fp) == 0;
}

bool FirmwareRuntime::removeFile(const std::string &name) const {
    return std::remove(resolvePath(name).c_str()) == 0;
}

bool FirmwareRuntime::bootAndRun(bool wasCrashReset) {
    bool guardExists = fileExists(kBootGuardFile);
    if (wasCrashReset || guardExists) {
        safeMode_ = true;
        if (guardExists) {
            removeFile(kBootGuardFile);
        }
        writeLine("WARN safe_mode_active");
        return false;
    }

    std::string target;
    if (fileExists("main.tryb")) {
        target = "main.tryb";
    } else if (fileExists("main.try")) {
        target = "main.try";
    } else {
        return false;
    }

    const uint8_t marker = '1';
    writeFileBytes(kBootGuardFile, &marker, 1, false);
    bootGuardStartMs_ = nowMs();
    bootGuardArmed_ = true;

    std::string err;
    bool ok = runFile(target, &err);
    if (bootGuardArmed_) {
        removeFile(kBootGuardFile);
        bootGuardArmed_ = false;
    }

    if (!ok && !err.empty()) {
        writeLine("ERR autostart: " + err);
    }
    return ok;
}

bool FirmwareRuntime::runFile(const std::string &name, std::string *errOut) {
    if (!vm_) {
        if (errOut) *errOut = "vm_not_initialized";
        return false;
    }
    if (!isValidFilename(name)) {
        if (errOut) *errOut = "invalid_filename";
        return false;
    }
    std::vector<uint8_t> data;
    if (!readFileBytes(name, data)) {
        if (errOut) *errOut = "not_found";
        return false;
    }

    interruptPending_.store(false, std::memory_order_release);
    trypillia_status_t st = TRYPILLIA_OK;
    if (endsWith(name, ".tryb")) {
        st = trypillia_exec_bytecode(vm_, data.data(), data.size());
    } else {
        std::string source(reinterpret_cast<const char *>(data.data()), data.size());
        std::string fullPath = resolvePath(name);
        st = trypillia_eval(vm_, source.c_str(), fullPath.c_str());
    }

    if (st != TRYPILLIA_OK) {
        const char *msg = trypillia_last_error(vm_);
        if (errOut) {
            *errOut = (msg && msg[0]) ? msg : "execution_failed";
        }
        return false;
    }
    return true;
}

void FirmwareRuntime::feedBytes(const uint8_t *data, size_t len) {
    if (!data || len == 0) {
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = data[i];
        if (!rawTargetName_.empty()) {
            rawBuffer_.push_back(b);
            if (rawBuffer_.size() >= rawExpectedBytes_) {
                bool ok = writeFileBytes(rawTargetName_, rawBuffer_.data(), rawBuffer_.size(), false);
                size_t written = rawBuffer_.size();
                rawTargetName_.clear();
                rawExpectedBytes_ = 0;
                rawBuffer_.clear();
                if (ok) {
                    writeLine("OK " + std::to_string(written));
                } else {
                    writeLine("ERR write_failed");
                }
            }
            continue;
        }

        if (b == 0x03) {
            requestInterrupt();
            rxBuffer_.clear();
            writeLine("ERR interrupted");
            continue;
        }
        if (b == '\r') {
            continue;
        }
        if (b == '\n') {
            std::string line = std::move(rxBuffer_);
            rxBuffer_.clear();
            handleLine(line);
            continue;
        }
        if (rxBuffer_.size() < kMaxLineBytes) {
            rxBuffer_.push_back(static_cast<char>(b));
        }
    }
}

void FirmwareRuntime::handleLine(const std::string &line) {
    std::string trimmed = trimCopy(line);
    if (trimmed.empty()) {
        return;
    }

    size_t sp = trimmed.find(' ');
    std::string cmd = (sp == std::string::npos) ? trimmed : trimmed.substr(0, sp);
    std::string rest = (sp == std::string::npos) ? std::string() : trimCopy(trimmed.substr(sp + 1));

    for (char &c : cmd) {
        c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }

    if (cmd == "FS1") {
        handleDrive(rest);
    } else if (polling_) {
        writeLine("ERR busy");
    } else if (cmd == "PING") {
        writeLine("PONG");
    } else if (cmd == "INFO") {
        handleInfo();
    } else if (cmd == "LS") {
        handleLs();
    } else if (cmd == "CAT") {
        handleCat(rest);
    } else if (cmd == "PUT") {
        handlePut(rest);
    } else if (cmd == "PUTB64") {
        handlePutB64(rest, false);
    } else if (cmd == "PUTB64A") {
        handlePutB64(rest, true);
    } else if (cmd == "RM") {
        handleRm(rest);
    } else if (cmd == "RUN") {
        handleRun(rest);
    } else if (cmd == "EVAL") {
        handleEval(rest);
    } else if (cmd == "GC") {
        if (!vm_) {
            writeLine("ERR vm_not_initialized");
            return;
        }
        trypillia_gc_collect(vm_);
        writeLine("OK " + std::to_string(trypillia_heap_estimate(vm_)));
    } else if (cmd == "RESET") {
        if (rest == "HARD" || rest == "hard") {
            writeLine("OK");
            if (cfg_.rebootFn) {
                cfg_.rebootFn();
            }
        } else {
            resetVm();
            writeLine("OK");
        }
    } else if (cmd == "HELP") {
        writeLine("PING INFO LS CAT PUT PUTB64 PUTB64A RM RUN EVAL GC RESET HELP");
        writeLine("OK");
    } else {
        writeLine("ERR unknown_command");
    }
}

void FirmwareRuntime::handleInfo() {
#ifdef TRYPILLIA_EMBEDDED_NO_COMPILER
    const char *compilerStr = "false";
#else
    const char *compilerStr = "true";
#endif
    size_t heapEst = vm_ ? trypillia_heap_estimate(vm_) : 0;
    std::ostringstream oss;
    oss << "OK {\"version\":\"" << cfg_.version
        << "\",\"chip\":\"" << cfg_.chip
        << "\",\"compiler\":" << compilerStr
        << ",\"safe_mode\":" << (safeMode_ ? "true" : "false")
        << ",\"heap_est\":" << heapEst
        << ",\"fs_root\":\"" << cfg_.fsRoot << "\"}";
    writeLine(oss.str());
}

void FirmwareRuntime::handleLs() {
    DIR *dir = ::opendir(cfg_.fsRoot.c_str());
    if (!dir) {
        writeLine("ERR fs_unavailable");
        return;
    }
    struct Entry {
        std::string name;
        size_t size;
    };
    std::vector<Entry> entries;
    while (struct dirent *ent = ::readdir(dir)) {
        if (std::strcmp(ent->d_name, ".") == 0 || std::strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        struct stat st{};
        std::string path = resolvePath(ent->d_name);
        if (::stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode)) {
            entries.push_back({ent->d_name, static_cast<size_t>(st.st_size)});
        }
    }
    ::closedir(dir);

    std::sort(entries.begin(), entries.end(), [](const Entry &a, const Entry &b) {
        return a.name < b.name;
    });
    for (const auto &e : entries) {
        writeLine(e.name + " " + std::to_string(e.size));
    }
    writeLine("OK");
}

void FirmwareRuntime::handleCat(const std::string &name) {
    if (!isValidFilename(name)) {
        writeLine("ERR invalid_filename");
        return;
    }
    std::vector<uint8_t> data;
    if (!readFileBytes(name, data)) {
        writeLine("ERR not_found");
        return;
    }
    writeLine("OK " + std::to_string(data.size()));
    if (!data.empty()) {
        writeRaw(reinterpret_cast<const char *>(data.data()), data.size());
    }
    writeRaw("\n", 1);
}

void FirmwareRuntime::handlePut(const std::string &args) {
    size_t sp = args.find(' ');
    if (sp == std::string::npos) {
        writeLine("ERR usage: PUT <name> <size>");
        return;
    }
    std::string name = args.substr(0, sp);
    std::string sizeStr = trimCopy(args.substr(sp + 1));
    if (!isValidFilename(name)) {
        writeLine("ERR invalid_filename");
        return;
    }
    if (sizeStr.empty()) {
        writeLine("ERR invalid_size");
        return;
    }
    for (unsigned char c : sizeStr) {
        if (!std::isdigit(c)) {
            writeLine("ERR invalid_size");
            return;
        }
    }
    size_t sz = std::strtoul(sizeStr.c_str(), nullptr, 10);
    if (sz > kMaxUploadBytes) {
        writeLine("ERR too_large");
        return;
    }
    if (sz == 0) {
        if (writeFileBytes(name, nullptr, 0, false)) {
            writeLine("OK 0");
        } else {
            writeLine("ERR write_failed");
        }
        return;
    }
    rawTargetName_ = name;
    rawExpectedBytes_ = sz;
    rawBuffer_.clear();
    rawBuffer_.reserve(sz);
    writeLine("READY");
}

void FirmwareRuntime::handlePutB64(const std::string &args, bool append) {
    size_t sp = args.find(' ');
    std::string name = (sp == std::string::npos) ? args : args.substr(0, sp);
    std::string b64 = (sp == std::string::npos) ? std::string() : trimCopy(args.substr(sp + 1));
    if (!isValidFilename(name)) {
        writeLine("ERR invalid_filename");
        return;
    }
    std::vector<uint8_t> decoded;
    if (!decodeBase64(b64, decoded)) {
        writeLine("ERR invalid_base64");
        return;
    }
    if (!writeFileBytes(name, decoded.data(), decoded.size(), append)) {
        writeLine("ERR write_failed");
        return;
    }
    writeLine("OK " + std::to_string(decoded.size()));
}

void FirmwareRuntime::handleRm(const std::string &name) {
    if (!isValidFilename(name)) {
        writeLine("ERR invalid_filename");
        return;
    }
    if (!removeFile(name)) {
        writeLine("ERR not_found");
        return;
    }
    writeLine("OK");
}

void FirmwareRuntime::handleRun(const std::string &name) {
    std::string err;
    if (!runFile(name, &err)) {
        writeLine("ERR " + err);
        return;
    }
    writeLine("OK");
}

void FirmwareRuntime::handleEval(const std::string &code) {
    if (!vm_) {
        writeLine("ERR vm_not_initialized");
        return;
    }
    if (code.empty()) {
        writeLine("ERR empty_code");
        return;
    }
    interruptPending_.store(false, std::memory_order_release);
    std::string evalFilename = cfg_.fsRoot + "/<uart>";
    trypillia_status_t st = trypillia_eval(vm_, code.c_str(), evalFilename.c_str());
    if (st != TRYPILLIA_OK) {
        const char *msg = trypillia_last_error(vm_);
        writeLine(std::string("ERR ") + ((msg && msg[0]) ? msg : "eval_failed"));
        return;
    }
    writeLine("OK");
}

} // namespace trypillia::esp32
