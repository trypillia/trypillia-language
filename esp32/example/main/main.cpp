#include "trypillia_embedded.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "trypillia";
static constexpr gpio_num_t LED_PIN = GPIO_NUM_2;

static void espPrintCallback(const char *text, void *userData)
{
    (void)userData;
    ESP_LOGI(TAG, "%s", text ? text : "");
}

static trypillia_val_t nativeGpioSet(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    (void)userData;
    if (argc != 2 || argv[0].type != TRYPILLIA_VAL_NUMBER || argv[1].type != TRYPILLIA_VAL_NUMBER)
        return trypillia_val_bool(0);

    int pin = static_cast<int>(argv[0].as.number);
    int level = argv[1].as.number != 0.0 ? 1 : 0;
    gpio_set_level(static_cast<gpio_num_t>(pin), level);
    return trypillia_val_bool(1);
}

static trypillia_val_t nativeGpioGet(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    (void)userData;
    if (argc != 1 || argv[0].type != TRYPILLIA_VAL_NUMBER)
        return trypillia_val_nil();

    int pin = static_cast<int>(argv[0].as.number);
    return trypillia_val_number(static_cast<double>(gpio_get_level(static_cast<gpio_num_t>(pin))));
}

static trypillia_val_t nativeDelayMs(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    (void)userData;
    if (argc != 1 || argv[0].type != TRYPILLIA_VAL_NUMBER)
        return trypillia_val_nil();

    uint32_t ms = static_cast<uint32_t>(argv[0].as.number);
    TickType_t ticks = pdMS_TO_TICKS(ms);
    vTaskDelay(ticks > 0 ? ticks : 1);
    return trypillia_val_nil();
}

static trypillia_val_t nativeFreeHeap(trypillia_vm_t *vm, int argc, const trypillia_val_t *argv, void *userData)
{
    (void)vm;
    (void)argc;
    (void)argv;
    (void)userData;
    return trypillia_val_number(static_cast<double>(esp_get_free_heap_size()));
}

extern "C" void app_main(void)
{
    gpio_config_t ioConf = {};
    ioConf.intr_type = GPIO_INTR_DISABLE;
    ioConf.mode = GPIO_MODE_INPUT_OUTPUT;
    ioConf.pin_bit_mask = (1ULL << LED_PIN);
    ioConf.pull_down_en = GPIO_PULLDOWN_DISABLE;
    ioConf.pull_up_en = GPIO_PULLUP_DISABLE;
    gpio_config(&ioConf);

    ESP_LOGI(TAG, "Starting Trypillia VM on ESP32-WROOM-32 (free heap: %lu bytes)",
             static_cast<unsigned long>(esp_get_free_heap_size()));

    trypillia_vm_t *vm = trypillia_vm_create();
    trypillia_set_print_callback(vm, espPrintCallback, nullptr);
    trypillia_register_native(vm, "gpio_set", 2, nativeGpioSet, nullptr);
    trypillia_register_native(vm, "gpio_get", 1, nativeGpioGet, nullptr);
    trypillia_register_native(vm, "delay_ms", 1, nativeDelayMs, nullptr);
    trypillia_register_native(vm, "free_heap", 0, nativeFreeHeap, nullptr);

    const char *script = R"(
        fn fib(n) {
            if (n <= 1) return n;
            return fib(n - 1) + fib(n - 2);
        }

        fn makeCounter(start) {
            let count = start;
            return fn() {
                count = count + 1;
                return count;
            };
        }

        let nextTick = makeCounter(0);
        let status = Json.stringify({"board": "ESP32-WROOM-32", "fib10": fib(10)});
        print("Trypillia status:", status);
        print("Free heap inside VM:", free_heap());

        let i = 0;
        while (i < 5) {
            gpio_set(2, 1);
            print("Blink", nextTick(), "LED=", gpio_get(2));
            delay_ms(250);
            gpio_set(2, 0);
            delay_ms(250);
            i = i + 1;
        }
    )";

    trypillia_status_t st = trypillia_eval(vm, script, "esp32_blink.try");
    if (st != TRYPILLIA_OK)
    {
        ESP_LOGE(TAG, "Script failed (%d): %s", static_cast<int>(st), trypillia_last_error(vm));
    }
    else
    {
        ESP_LOGI(TAG, "Script completed cleanly (VM tracked bytes: %u)",
                 static_cast<unsigned>(trypillia_bytes_allocated(vm)));
    }

    trypillia_gc_collect(vm);
    trypillia_vm_destroy(vm);
}
