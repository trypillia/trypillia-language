# Trypillia on ESP32 (ESP32-WROOM-32 / Xtensa LX6)

Trypillia provides `TRYPILLIA_EMBEDDED`, a stripped-down 32-bit VM & compiler static library designed for microcontrollers without desktop dependencies (`mbedtls`, `libffi`, `sljit`, `mmap`, `sigaction`, `<filesystem>`, `<thread>`).

## 1. Cross-compile `libtrypillia_embedded.a` (standalone check)

With `xtensa-esp32-elf-gcc` / `xtensa-esp32-elf-g++` in `PATH` (or via `-DESP32_TOOLCHAIN_BIN=...`):

```bash
cmake -S . -B build-esp32 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-esp32.cmake
cmake --build build-esp32 -j
```

This produces `build-esp32/libtrypillia_embedded.a` and exposes the C API in `include/trypillia_embedded.h`.

## 2. Build & flash the ESP-IDF firmware example (ESP32-WROOM-32)

With ESP-IDF (`>= 5.0`) sourced (`source $IDF_PATH/export.sh`):

```bash
cd esp32/example
idf.py set-target esp32
idf.py build
idf.py -p /dev/ttyUSB0 flash monitor
```

### Example features
- Hooks Trypillia `print(...)` to `ESP_LOGI`.
- Exposes `gpio_set(pin, level)`, `gpio_get(pin)`, `delay_ms(ms)`, and `free_heap()` via `trypillia_register_native`.
- Computes Fibonacci, closures, and JSON, then blinks the onboard LED (`GPIO_NUM_2`).

### Notes
- The VM stack defaults to `STACK_MAX = 1024` (8 KB) and `nextGC = 64 KB` in embedded mode, with software stack-overflow checks (`setjmp`/`longjmp`).
- `esp32/example/sdkconfig.defaults` sets `CONFIG_ESP_MAIN_TASK_STACK_SIZE=16384`, `CONFIG_COMPILER_CXX_EXCEPTIONS=y`, `CONFIG_COMPILER_CXX_RTTI=y`, and `CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE=y`.
- `Net` (`Http.get`, `Http.post`, and `Socket.connect` / `listen` / `accept` / `send` / `recv` / `close`) is enabled in ESP-IDF builds via `esp_http_client` (HTTP and HTTPS with `esp_crt_bundle`) and lwIP BSD sockets. For bare-metal builds without lwIP, plug in custom callbacks using `trypillia_set_net_transport()`.

```try
let res = Http.get("https://httpbin.org/get");
if (res.isOk) {
    print("Response:", res.unwrap());
}
```

- Enabled stdlib modules in ESP-IDF/embedded mode: `Core`, `Math`, `Json`, `String`, `Time` (`vTaskDelay`), `List`, `Map`, `Random` (`esp_random`), `Promise`, `Net` (`esp_http_client` + lwIP sockets), `Crypto` (`mbedtls_sha1` + Base64), `FS` (ESP-IDF VFS for SPIFFS/LittleFS/SD), `WebSocket` (lwIP RFC 6455), and `Terminal` (UART/stdio ANSI console).
- File `import` / `load` and remaining desktop-only modules (`OS`, `Worker`, `FFI`, `Test`, `Regex` optional via `-DTRYPILLIA_EMBEDDED_REGEX=1`, JIT, AOT) remain excluded in `TRYPILLIA_EMBEDDED` mode.
