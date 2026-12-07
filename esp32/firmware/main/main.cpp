#include <atomic>
#include <cstdint>
#include <cstdio>

#include "driver/uart.h"
#include "esp_err.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_spiffs.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "EspHal.h"
#include "FirmwareRuntime.h"

namespace {

constexpr const char *kTag = "trypillia_fw";
constexpr uart_port_t kUartPort = UART_NUM_0;
constexpr int kUartBaud = 115200;
constexpr size_t kRxStreamSize = 4096;

StreamBufferHandle_t s_rxStream = nullptr;
std::atomic<trypillia::esp32::FirmwareRuntime *> s_runtime{nullptr};
std::atomic<bool> s_busyRunning{false};

void uartWriteBytes(const char *data, size_t len) {
    if (data && len > 0) {
        uart_write_bytes(kUartPort, data, len);
    }
}

void uartRxTask(void *arg) {
    (void)arg;
    uint8_t buf[128];
    while (true) {
        int n = uart_read_bytes(kUartPort, buf, sizeof(buf), pdMS_TO_TICKS(20));
        if (n <= 0) {
            continue;
        }
        for (int i = 0; i < n; ++i) {
            uint8_t b = buf[i];
            if (b == 0x03) {
                auto *rt = s_runtime.load(std::memory_order_acquire);
                if (rt) {
                    rt->requestInterrupt();
                }
                if (s_busyRunning.load(std::memory_order_acquire)) {
                    continue;
                }
            }
            if (s_rxStream) {
                xStreamBufferSend(s_rxStream, &b, 1, pdMS_TO_TICKS(10));
            }
        }
    }
}

bool initNvs() {
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    if (ret != ESP_OK) {
        ESP_LOGE(kTag, "nvs_flash_init failed: %s", esp_err_to_name(ret));
        return false;
    }
    return true;
}

bool initSpiffs() {
    esp_vfs_spiffs_conf_t conf{};
    conf.base_path = "/fs";
    conf.partition_label = "storage";
    conf.max_files = 8;
    conf.format_if_mount_failed = true;

    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(kTag, "SPIFFS mount failed: %s", esp_err_to_name(ret));
        return false;
    }
    size_t total = 0, used = 0;
    if (esp_spiffs_info(conf.partition_label, &total, &used) == ESP_OK) {
        ESP_LOGI(kTag, "SPIFFS mounted at /fs (%u/%u bytes used)",
                 static_cast<unsigned>(used), static_cast<unsigned>(total));
    }
    return true;
}

void initUart() {
    uart_config_t cfg{};
    cfg.baud_rate = kUartBaud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.source_clk = UART_SCLK_DEFAULT;

    uart_driver_install(kUartPort, 2048, 0, 0, nullptr, 0);
    uart_param_config(kUartPort, &cfg);
}

bool isCrashResetReason(esp_reset_reason_t r) {
    switch (r) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_BROWNOUT:
        return true;
    default:
        return false;
    }
}

} // namespace

extern "C" void app_main(void) {
    initNvs();
    esp_netif_init();
    esp_event_loop_create_default();
    initSpiffs();
    initUart();

    s_rxStream = xStreamBufferCreate(kRxStreamSize, 1);

    trypillia::esp32::FirmwareConfig fwCfg;
    fwCfg.fsRoot = "/fs";
    fwCfg.version = "0.1.0";
#ifdef CONFIG_IDF_TARGET
    fwCfg.chip = CONFIG_IDF_TARGET;
#else
    fwCfg.chip = "esp32";
#endif
    fwCfg.maxMemBytes = 256 * 1024;
    fwCfg.stepHookInterval = 1024;
    fwCfg.writeSerial = &uartWriteBytes;
    fwCfg.delayMs = [](uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); };
    fwCfg.rebootFn = []() { esp_restart(); };
    fwCfg.yieldHook = []() { vTaskDelay(1); };
    fwCfg.registerNatives = &trypillia::esp32::registerEspHal;

    trypillia::esp32::FirmwareRuntime runtime(fwCfg);
    s_runtime.store(&runtime, std::memory_order_release);

    xTaskCreate(&uartRxTask, "tryp_uart_rx", 3072, nullptr, 10, nullptr);

    bool wasCrash = isCrashResetReason(esp_reset_reason());
    uartWriteBytes("TRYPILLIA_ESP32 READY\n", 22);

    s_busyRunning.store(true, std::memory_order_release);
    runtime.bootAndRun(wasCrash);
    s_busyRunning.store(false, std::memory_order_release);

    uint8_t chunk[256];
    while (true) {
        size_t got = xStreamBufferReceive(s_rxStream, chunk, sizeof(chunk), pdMS_TO_TICKS(50));
        if (got > 0) {
            s_busyRunning.store(true, std::memory_order_release);
            runtime.feedBytes(chunk, got);
            s_busyRunning.store(false, std::memory_order_release);
        }
    }
}
