#include "FirmwareRuntime.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <sstream>
#include <sys/stat.h>
#include <utime.h>
#include <unistd.h>
#ifdef ESP_PLATFORM
#include "esp_spiffs.h"
#endif

namespace trypillia::esp32 {
namespace {
constexpr size_t chunkSize = 512;
constexpr long partitionSize = 1536 * 1024;

std::string hex(const std::string &bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(bytes.size() * 2);
    for (unsigned char c : bytes) {
        result += digits[c >> 4];
        result += digits[c & 15];
    }
    return result;
}

bool decode(const std::string &s, std::string &out) {
    if (s.size() % 2 || s.find_first_not_of("0123456789abcdef") != std::string::npos)
        return false;
    auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'a' + 10; };
    out.reserve(s.size() / 2);
    for (size_t i = 0; i < s.size(); i += 2)
        out += static_cast<char>((digit(s[i]) << 4) | digit(s[i + 1]));
    return true;
}

bool filename(const std::string &encoded, std::string &name) {
    return decode(encoded, name) && FirmwareRuntime::isValidFilename(name) && name.size() <= 30 &&
           name != ".boot_guard";
}

std::string failure() {
    switch (errno) {
    case ENOENT:
        return "ENOENT";
    case EEXIST:
        return "EEXIST";
    case ENOSPC:
        return "ENOSPC";
    default:
        return "EIO";
    }
}

bool extendTo(FILE *f, long size) {
    if (fseek(f, 0, SEEK_END))
        return false;
    long end = ftell(f);
    if (end < 0)
        return false;
    static const char zeros[chunkSize]{};
    while (end < size) {
        size_t n = std::min<long>(size - end, sizeof(zeros));
        if (fwrite(zeros, 1, n, f) != n)
            return false;
        end += n;
    }
    return true;
}

// SPIFFS cannot rename over an existing entry. Preserve the old entry until
// the replacement is in place. Both internal names are invalid user names.
constexpr char backup[] = ".drive..old";
constexpr char journal[] = ".drive..dest";
} // namespace

bool FirmwareRuntime::recoverDriveRename() {
    if (!fileExists(backup)) {
        return !fileExists(journal) || removeFile(journal);
    }
    std::vector<uint8_t> bytes;
    if (!readFileBytes(journal, bytes))
        return false;
    std::string dest(bytes.begin(), bytes.end());
    if (!isValidFilename(dest) || dest == ".boot_guard")
        return false;
    if (fileExists(dest)) {
        if (!removeFile(backup))
            return false;
    } else if (rename(resolvePath(backup).c_str(), resolvePath(dest).c_str())) {
        return false;
    }
    return removeFile(journal);
}

// Hex fields keep filenames and arbitrary binary data separate from console output.
void FirmwareRuntime::handleDrive(const std::string &args) {
    std::istringstream in(args);
    std::string id, op, encoded, name;
    in >> id >> op >> encoded;
    if (id.empty() || id.size() > 16 || id.find_first_not_of("0123456789abcdef") != std::string::npos)
        return;
    auto reply = [&](const std::string &value) { writeLine("@FS1 " + id + " " + value); };
    if (op == "hello") {
        reply("OK Trypillia");
        return;
    }
    if (op == "space") {
        size_t total = partitionSize, used = 0;
#ifdef ESP_PLATFORM
        if (esp_spiffs_info("storage", &total, &used) != ESP_OK) {
            reply("EIO");
            return;
        }
#endif
        reply("OK " + std::to_string(total) + " " + std::to_string(total - std::min(total, used)));
        return;
    }
    if (op == "list") {
        DIR *dir = opendir(cfg_.fsRoot.c_str());
        if (!dir) {
            reply("EIO");
            return;
        }
        while (auto *entry = readdir(dir)) {
            std::string n = entry->d_name;
            if (isValidFilename(n) && n != ".boot_guard")
                reply("ENTRY " + hex(n));
        }
        closedir(dir);
        reply("OK");
        return;
    }
    if (!filename(encoded, name)) {
        reply("EINVAL");
        return;
    }
    std::string path = resolvePath(name);
    if (op == "stat") {
        struct stat st{};
        if (stat(path.c_str(), &st))
            reply(failure());
        else
            reply("OK " + std::to_string(st.st_size) + " " + std::to_string(st.st_mtime));
        return;
    }
    if (op == "mtime") {
        struct utimbuf times{};
        if (!(in >> times.modtime)) {
            reply("EINVAL");
            return;
        }
        times.actime = times.modtime;
        reply(utime(path.c_str(), &times) ? failure() : "OK");
        return;
    }
    if (op == "remove") {
        reply(remove(path.c_str()) ? failure() : "OK");
        return;
    }
    if (op == "rename") {
        std::string target, dest;
        if (!(in >> target) || !filename(target, dest)) {
            reply("EINVAL");
            return;
        }
        if (!fileExists(name)) {
            reply("ENOENT");
            return;
        }
        if (dest == name) {
            reply("OK");
            return;
        }
        if (!recoverDriveRename()) {
            reply("EIO");
            return;
        }
        auto targetPath = resolvePath(dest);
        if (fileExists(dest)) {
            if (!writeFileBytes(journal, reinterpret_cast<const uint8_t *>(dest.data()), dest.size(),
                                false) ||
                rename(targetPath.c_str(), resolvePath(backup).c_str())) {
                reply(failure());
                return;
            }
        }
        std::string result = rename(path.c_str(), targetPath.c_str()) ? failure() : "OK";
        reply(recoverDriveRename() ? result : "EIO");
        return;
    }
    if (op == "create") {
        if (fileExists(name)) {
            reply("EEXIST");
            return;
        }
        reply(writeFileBytes(name, nullptr, 0, false) ? "OK" : failure());
        return;
    }
    long offset;
    if (!(in >> offset) || offset < 0 || offset > partitionSize) {
        reply("EINVAL");
        return;
    }
    if (op != "read" && op != "write" && op != "truncate") {
        reply("EINVAL");
        return;
    }
    FILE *f = fopen(path.c_str(), op == "read" ? "rb" : "r+b");
    if (!f) {
        reply(failure());
        return;
    }
    std::string result = "EINVAL";
    if (op == "truncate") {
        result =
            extendTo(f, offset) && fflush(f) == 0 && ftruncate(fileno(f), offset) == 0 ? "OK" : failure();
    } else if (op == "read" && fseek(f, offset, SEEK_SET)) {
        result = failure();
    } else if (op == "read") {
        size_t count;
        if (in >> count && count <= chunkSize) {
            std::string bytes(count, '\0');
            bytes.resize(fread(bytes.data(), 1, count, f));
            result = ferror(f) ? failure() : "OK " + hex(bytes);
        }
    } else {
        std::string payload, bytes;
        if (in >> payload && payload.size() <= 2 * chunkSize && decode(payload, bytes)) {
            result = extendTo(f, offset) && fseek(f, offset, SEEK_SET) == 0 &&
                             fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size()
                         ? "OK"
                         : failure();
        }
    }
    if (fclose(f))
        result = failure();
    reply(result);
}
} // namespace trypillia::esp32
