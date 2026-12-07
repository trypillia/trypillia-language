# Trypillia on ESP32 (Base Firmware & Embedded SDK)

Trypillia provides `TRYPILLIA_EMBEDDED`, a stripped-down 32-bit VM & compiler static library designed for microcontrollers without desktop dependencies (`libffi`, `sljit`, `mmap`, `sigaction`, `<filesystem>`, `<thread>`).

## 1. Base Firmware (`esp32/firmware/`)

Like MicroPython, the Trypillia Base Firmware lets you flash the chip once and iterate over UART by uploading `.try` scripts or `.tryb` bytecode directly to on-chip SPIFFS (`/fs`).

### Flash a prebuilt image (`esptool.py`)

Download `trypillia-<target>.bin` (`esp32`, `esp32s3`, or `esp32c3`) from CI artifacts or GitHub Releases and flash at offset `0x0`:

```bash
esptool.py --chip esp32 --port /dev/ttyUSB0 --baud 460800 write_flash -z 0x0 trypillia-esp32.bin
```

### Build the Base Firmware from source

With ESP-IDF (`>= 5.0`, tested with `v5.3`) sourced (`source $IDF_PATH/export.sh`):

```bash
cd esp32/firmware
idf.py set-target esp32   # or esp32s3, esp32c3
idf.py build
idf.py -p /dev/ttyUSB0 flash
```

### Upload & run scripts with `esp32/tools/trypillia_esp.py`

Install `pyserial` (`pip install pyserial`), then interact with SPIFFS (`/fs`) and the VM over UART (`115200 8N1`):

```bash
./esp32/tools/trypillia_esp.py -p /dev/ttyUSB0 ping
./esp32/tools/trypillia_esp.py -p /dev/ttyUSB0 info
./esp32/tools/trypillia_esp.py -p /dev/ttyUSB0 upload my_app.try main.try --run
./esp32/tools/trypillia_esp.py -p /dev/ttyUSB0 ls
./esp32/tools/trypillia_esp.py -p /dev/ttyUSB0 eval 'print(sys_free_heap());'
./esp32/tools/trypillia_esp.py -p /dev/ttyUSB0 monitor
```

In `monitor`, press `Ctrl+C` (`0x03`) to interrupt a running script immediately from the UART RX task, or `Ctrl+]` to exit.

### Boot Autostart & Safe Mode

1. On boot, the firmware inspects `esp_reset_reason()` and checks for `/fs/.boot_guard`.
2. If the previous boot crashed (`PANIC`, `WDT`, `BROWNOUT`) or left `.boot_guard` behind, the firmware clears `.boot_guard`, enters **Safe Mode** (`WARN safe_mode_active`), skips autostart, and drops straight into the UART shell so you can inspect or remove a broken script (`rm main.try`).
3. Otherwise it creates `.boot_guard`, runs `/fs/main.tryb` if present (preferred) or `/fs/main.try`, and deletes `.boot_guard` upon clean completion.

### Native Hardware API (HAL)

| Category | Functions |
| :--- | :--- |
| **GPIO** | `gpio_mode(pin, mode)` (`0`=input, `1`=output, `2`=input_pullup), `gpio_write(pin, level)`, `gpio_read(pin)` |
| **PWM (LEDC)** | `pwm_setup(channel, pin, freq_hz, res_bits)`, `pwm_duty(channel, duty)`, `pwm_stop(channel)` |
| **ADC** | `adc_read(channel)` |
| **I2C** | `i2c_init(sda, scl, freq_hz)`, `i2c_write_reg(addr, reg, val)`, `i2c_read_reg(addr, reg)` |
| **Wi-Fi** | `wifi_connect(ssid, pass)`, `wifi_ip()`, `wifi_status()`, `wifi_disconnect()` |
| **System** | `sys_free_heap()`, `sys_uptime_ms()`, `sys_reboot()`, `sys_deep_sleep_ms(ms)` |

### UART Line Protocol

Commands are newline-terminated (`\n`, `115200 8N1`):

- `PING` -> `PONG`
- `INFO` -> `OK {"version":...,"chip":...,"compiler":...,"safe_mode":...,"heap_est":...,"fs_root":"/fs"}`
- `LS` -> `<name> <size>` lines ending with `OK`
- `CAT <name>` -> `OK <size>` followed by `<size>` raw bytes and `\n`
- `PUT <name> <size>` -> `READY`, followed by `<size>` raw bytes -> `OK <size>`
- `PUTB64 <name> <base64>` / `PUTB64A <name> <base64>` -> overwrite or append decoded bytes -> `OK <bytes>`
- `RM <name>`, `RUN <name>`, `EVAL <code>`, `GC`, `RESET [HARD]`, `HELP`
- Sending `0x03` outside raw `PUT` interrupts execution (`ERR interrupted`).

## 2. Bytecode-only Mode (`TRYPILLIA_EMBEDDED_NO_COMPILER`)

Pass `-DTRYPILLIA_EMBEDDED_NO_COMPILER=ON` (or `CONFIG_TRYPILLIA_NO_COMPILER=y`) to strip the lexer, parser, AST, and compiler, shrinking `libtrypillia_embedded.a` so the device runs precompiled `.tryb` files (`main.tryb`, `RUN app.tryb`) with lower flash footprint. `EVAL` reports `ERR ...` cleanly in this mode.

## 3. Cross-compile `libtrypillia_embedded.a` (standalone check)

With `xtensa-esp32-elf-gcc` / `xtensa-esp32-elf-g++` in `PATH` (or via `-DESP32_TOOLCHAIN_BIN=...`):

```bash
cmake -S . -B build-esp32 -DCMAKE_TOOLCHAIN_FILE=cmake/toolchain-esp32.cmake
cmake --build build-esp32 -j
```

This produces `build-esp32/libtrypillia_embedded.a` and exposes the C API in `include/trypillia_embedded.h`.

## 4. Minimal Embedding Example (`esp32/example/`)

With ESP-IDF (`>= 5.0`) sourced:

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
- The VM stack defaults to `STACK_MAX = 1024` (8 KB) and `nextGC = 64 KB` in embedded mode, with software call-depth and operand stack bounds checks instead of C++ exceptions or `setjmp`/`longjmp`.
- `esp32/example/sdkconfig.defaults` sets `CONFIG_ESP_MAIN_TASK_STACK_SIZE=16384`, `CONFIG_COMPILER_CXX_EXCEPTIONS=y`, `CONFIG_COMPILER_CXX_RTTI=y`, and `CONFIG_PARTITION_TABLE_SINGLE_APP_LARGE=y`.
