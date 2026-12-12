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

### Copy files from Linux or Windows over USB

With the FS1 firmware and the desktop helper installed, plug in the CH340 board. In GNOME Files, Dolphin or another Linux file manager, open **Home → Trypillia**. In Windows Explorer, open **This PC → Trypillia**. Copy, open, rename or delete files there. The helper uses the USB serial port directly. Only one application can own the port at a time.

Copy a script as `main.try` to select it for the next normal boot. A running script continues using its loaded code while the files change. The existing safe-mode and `main.tryb` boot precedence still apply. SPIFFS exposes a single directory with at most 30 UTF-8 bytes per filename. Wait for the copy to finish before unplugging the cable.

**One-time desktop setup**

- Linux requires libfuse 2, the matching `fusermount` helper and read/write access to the serial device. Run `install-linux.sh` from the unpacked Linux bundle as the desktop user. It enables a user service, or desktop autostart on systems without a user service manager. On desktops using udev and logind, installing the supplied `70-trypillia-ch340.rules` in `/etc/udev/rules.d/`, reloading udev rules and reconnecting grants the active user access to this CH340 model.
- Windows x64 requires [WinFsp](https://winfsp.dev/rel/). Run `install-windows.cmd` from the unpacked Windows bundle. It installs the helper for the current user and enables it at sign-in.
- The helper discovers CH340 devices (`1a86:7523`) and verifies a Trypillia handshake before mounting. For another USB–UART adapter, select it with `trypillia-drive -port /dev/ttyACM0` or `trypillia-drive.exe -port COM5`. The `-mount` option overrides the default directory or Windows drive letter.

To build from source, use Go 1.22 or newer in `esp32/tools/drive`. Linux also needs a C compiler and the libfuse 2 development headers. Keep the matching installer alongside the executable.

```sh
go build -o trypillia-drive .
GOOS=windows GOARCH=amd64 CGO_ENABLED=0 go build -ldflags="-H windowsgui" -o trypillia-drive.exe .
```

### Copy files from Android over USB

Install the app from `esp32/tools/android` (see its [README](tools/android/README.md)) and connect the CH340 board with an OTG cable. The board appears as **Trypillia** in the Files app, in Total Commander and in any app that uses the system file picker. It uses the same FS1 protocol as the desktop helper, which lives in `esp32/tools/fs1`.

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
3. Otherwise it creates `.boot_guard`, runs `/fs/main.tryb` if present (preferred) or `/fs/main.try`, and deletes `.boot_guard` once the script has run stably for 3 seconds (or upon clean completion) so power cycles of long-running loops do not falsely trigger Safe Mode.

### OOP & SPIFFS File Modules

The embedded VM supports full Trypillia OOP (`class`, inheritance `<`, methods, fields, `this`) and file modules (`import "sensor.try";` / `load "sensor.try";`) stored directly in `/fs`:

- Modules are resolved inside SPIFFS (`/fs/<name>`), deduplicated by canonical path on repeated imports, and guarded against path traversal or internal files (`.boot_guard`, `.drive..old`, `.drive..dest`).
- When targeting `TRYPILLIA_EMBEDDED_NO_COMPILER`, compile multi-file programs into a single self-contained `.tryb` bundle on desktop (`compile` resolves `import` statements at compile time).

### Native Hardware API (HAL)

| Category | Functions |
| :--- | :--- |
| **GPIO & IRQ** | `gpio_mode(pin, mode)` (`0`=input, `1`=output, `2`=input_pullup), `gpio_write(pin, level)`, `gpio_read(pin)`, `gpio_irq_attach(pin, edge)` (`1`=posedge, `2`=negedge, `3`=anyedge), `gpio_irq_detach(pin)`, `gpio_irq_poll()` |
| **PWM (LEDC)** | `pwm_setup(channel, pin, freq_hz, res_bits)`, `pwm_duty(channel, duty)`, `pwm_stop(channel)` |
| **ADC & DAC** | `adc_read(channel)`, `dac_write(channel, value)` (`esp32` DAC `0..1`, returns `false` where unsupported) |
| **I2C** | `i2c_init(sda, scl, freq_hz)`, `i2c_write_reg(addr, reg, val)`, `i2c_read_reg(addr, reg)`, `i2c_write_bytes(addr, bytes)`, `i2c_read_bytes(addr, count)`, `i2c_scan()` |
| **UART1/2** | `uart_init(port, tx, rx, baud)`, `uart_write(port, str_or_bytes)`, `uart_read(port, max_len, timeout_ms)`, `uart_read_bytes(port, max_len, timeout_ms)`, `uart_deinit(port)` |
| **SPI** | `spi_init(mosi, miso, sclk, cs, freq_hz)`, `spi_transfer(bytes)`, `spi_deinit()` |
| **NeoPixel (RMT)** | `neopixel_init(pin, count)`, `neopixel_set(index, r, g, b)`, `neopixel_clear()`, `neopixel_show()` |
| **NVS Flash** | `nvs_set_str(key, val)`, `nvs_get_str(key)`, `nvs_set_int(key, val)`, `nvs_get_int(key)`, `nvs_erase(key)` |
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
