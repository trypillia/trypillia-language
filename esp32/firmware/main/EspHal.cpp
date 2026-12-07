#include "EspHal.h"

#include <chrono>
#include <cstring>

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#endif

namespace trypillia::esp32 {

namespace {

bool asNumber(const trypillia_val_t &v, double &out) {
    if (v.type != TRYPILLIA_VAL_NUMBER) {
        return false;
    }
    out = v.as.number;
    return true;
}

bool asInt(const trypillia_val_t &v, int &out) {
    if (v.type != TRYPILLIA_VAL_NUMBER) {
        return false;
    }
    out = static_cast<int>(v.as.number);
    return true;
}

const char *asString(const trypillia_val_t &v) {
    return (v.type == TRYPILLIA_VAL_STRING && v.as.string) ? v.as.string : nullptr;
}

#ifdef ESP_PLATFORM

constexpr int kWifiConnectedBit = BIT0;
constexpr int kWifiFailBit = BIT1;

bool s_adcReady = false;
adc_oneshot_unit_handle_t s_adcHandle = nullptr;

bool s_i2cReady = false;
i2c_master_bus_handle_t s_i2cBus = nullptr;

bool s_wifiInit = false;
EventGroupHandle_t s_wifiEvents = nullptr;
int s_wifiStatus = 0; // 0=disconnected, 1=connecting, 2=connected
char s_wifiIp[32] = "";
int s_wifiRetries = 0;

void wifiEventHandler(void *arg, esp_event_base_t base, int32_t id, void *data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_wifiIp[0] = '\0';
        if (s_wifiRetries < 3 && s_wifiStatus == 1) {
            ++s_wifiRetries;
            esp_wifi_connect();
        } else {
            s_wifiStatus = 0;
            if (s_wifiEvents) {
                xEventGroupSetBits(s_wifiEvents, kWifiFailBit);
            }
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        auto *ev = static_cast<ip_event_got_ip_t *>(data);
        esp_ip4addr_ntoa(&ev->ip_info.ip, s_wifiIp, sizeof(s_wifiIp));
        s_wifiStatus = 2;
        s_wifiRetries = 0;
        if (s_wifiEvents) {
            xEventGroupSetBits(s_wifiEvents, kWifiConnectedBit);
        }
    }
}

void ensureWifiInit() {
    if (s_wifiInit) {
        return;
    }
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    esp_wifi_init(&cfg);
    s_wifiEvents = xEventGroupCreate();
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifiEventHandler, nullptr, nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifiEventHandler, nullptr, nullptr);
    s_wifiInit = true;
}

bool ensureI2cDevice(uint8_t addr, i2c_master_dev_handle_t &outDev) {
    if (!s_i2cReady || !s_i2cBus) {
        return false;
    }
    i2c_device_config_t devCfg{};
    devCfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    devCfg.device_address = addr;
    devCfg.scl_speed_hz = 100000;
    return i2c_master_bus_add_device(s_i2cBus, &devCfg, &outDev) == ESP_OK;
}

trypillia_val_t halGpioMode(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, mode = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], mode) || pin < 0) {
        return trypillia_val_bool(0);
    }
    gpio_config_t io{};
    io.pin_bit_mask = (1ULL << pin);
    io.intr_type = GPIO_INTR_DISABLE;
    if (mode == 1) {
        io.mode = GPIO_MODE_OUTPUT;
    } else if (mode == 2) {
        io.mode = GPIO_MODE_INPUT;
        io.pull_up_en = GPIO_PULLUP_ENABLE;
    } else {
        io.mode = GPIO_MODE_INPUT;
    }
    return trypillia_val_bool(gpio_config(&io) == ESP_OK ? 1 : 0);
}

trypillia_val_t halGpioWrite(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, level = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], level) || pin < 0) {
        return trypillia_val_bool(0);
    }
    return trypillia_val_bool(gpio_set_level(static_cast<gpio_num_t>(pin), level ? 1 : 0) == ESP_OK ? 1 : 0);
}

trypillia_val_t halGpioRead(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0;
    if (argc != 1 || !asInt(argv[0], pin) || pin < 0) {
        return trypillia_val_number(-1);
    }
    return trypillia_val_number(gpio_get_level(static_cast<gpio_num_t>(pin)));
}

trypillia_val_t halPwmSetup(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0, pin = 0, freq = 0, bits = 0;
    if (argc != 4 || !asInt(argv[0], ch) || !asInt(argv[1], pin) ||
        !asInt(argv[2], freq) || !asInt(argv[3], bits)) {
        return trypillia_val_bool(0);
    }
    if (ch < 0 || ch >= LEDC_CHANNEL_MAX || pin < 0 || freq <= 0 || bits < 1 || bits > 14) {
        return trypillia_val_bool(0);
    }
    ledc_timer_config_t tcfg{};
    tcfg.speed_mode = LEDC_LOW_SPEED_MODE;
    tcfg.duty_resolution = static_cast<ledc_timer_bit_t>(bits);
    tcfg.timer_num = static_cast<ledc_timer_t>(ch % LEDC_TIMER_MAX);
    tcfg.freq_hz = static_cast<uint32_t>(freq);
    tcfg.clk_cfg = LEDC_AUTO_CLK;
    if (ledc_timer_config(&tcfg) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    ledc_channel_config_t ccfg{};
    ccfg.speed_mode = LEDC_LOW_SPEED_MODE;
    ccfg.channel = static_cast<ledc_channel_t>(ch);
    ccfg.timer_sel = tcfg.timer_num;
    ccfg.gpio_num = pin;
    ccfg.duty = 0;
    ccfg.hpoint = 0;
    return trypillia_val_bool(ledc_channel_config(&ccfg) == ESP_OK ? 1 : 0);
}

trypillia_val_t halPwmDuty(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0, duty = 0;
    if (argc != 2 || !asInt(argv[0], ch) || !asInt(argv[1], duty) || ch < 0 || ch >= LEDC_CHANNEL_MAX || duty < 0) {
        return trypillia_val_bool(0);
    }
    if (ledc_set_duty(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(ch), static_cast<uint32_t>(duty)) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    return trypillia_val_bool(ledc_update_duty(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(ch)) == ESP_OK ? 1 : 0);
}

trypillia_val_t halPwmStop(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0;
    if (argc != 1 || !asInt(argv[0], ch) || ch < 0 || ch >= LEDC_CHANNEL_MAX) {
        return trypillia_val_bool(0);
    }
    return trypillia_val_bool(ledc_stop(LEDC_LOW_SPEED_MODE, static_cast<ledc_channel_t>(ch), 0) == ESP_OK ? 1 : 0);
}

trypillia_val_t halAdcRead(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0;
    if (argc != 1 || !asInt(argv[0], ch) || ch < 0) {
        return trypillia_val_number(-1);
    }
    if (!s_adcReady) {
        adc_oneshot_unit_init_cfg_t ucfg{};
        ucfg.unit_id = ADC_UNIT_1;
        if (adc_oneshot_new_unit(&ucfg, &s_adcHandle) != ESP_OK) {
            return trypillia_val_number(-1);
        }
        s_adcReady = true;
    }
    adc_oneshot_chan_cfg_t ccfg{};
    ccfg.bitwidth = ADC_BITWIDTH_DEFAULT;
    ccfg.atten = ADC_ATTEN_DB_12;
    if (adc_oneshot_config_channel(s_adcHandle, static_cast<adc_channel_t>(ch), &ccfg) != ESP_OK) {
        return trypillia_val_number(-1);
    }
    int raw = -1;
    if (adc_oneshot_read(s_adcHandle, static_cast<adc_channel_t>(ch), &raw) != ESP_OK) {
        return trypillia_val_number(-1);
    }
    return trypillia_val_number(raw);
}

trypillia_val_t halI2cInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int sda = 0, scl = 0, freq = 0;
    if (argc != 3 || !asInt(argv[0], sda) || !asInt(argv[1], scl) || !asInt(argv[2], freq) ||
        sda < 0 || scl < 0 || freq <= 0) {
        return trypillia_val_bool(0);
    }
    if (s_i2cReady && s_i2cBus) {
        i2c_del_master_bus(s_i2cBus);
        s_i2cBus = nullptr;
        s_i2cReady = false;
    }
    i2c_master_bus_config_t bcfg{};
    bcfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bcfg.i2c_port = I2C_NUM_0;
    bcfg.sda_io_num = static_cast<gpio_num_t>(sda);
    bcfg.scl_io_num = static_cast<gpio_num_t>(scl);
    bcfg.glitch_ignore_cnt = 7;
    bcfg.flags.enable_internal_pullup = true;
    if (i2c_new_master_bus(&bcfg, &s_i2cBus) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    s_i2cReady = true;
    return trypillia_val_bool(1);
}

trypillia_val_t halI2cWriteReg(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0, reg = 0, val = 0;
    if (argc != 3 || !asInt(argv[0], addr) || !asInt(argv[1], reg) || !asInt(argv[2], val)) {
        return trypillia_val_bool(0);
    }
    i2c_master_dev_handle_t dev = nullptr;
    if (!ensureI2cDevice(static_cast<uint8_t>(addr), dev)) {
        return trypillia_val_bool(0);
    }
    uint8_t payload[2] = {static_cast<uint8_t>(reg), static_cast<uint8_t>(val)};
    esp_err_t err = i2c_master_transmit(dev, payload, sizeof(payload), 200);
    i2c_master_bus_rm_device(dev);
    return trypillia_val_bool(err == ESP_OK ? 1 : 0);
}

trypillia_val_t halI2cReadReg(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0, reg = 0;
    if (argc != 2 || !asInt(argv[0], addr) || !asInt(argv[1], reg)) {
        return trypillia_val_number(-1);
    }
    i2c_master_dev_handle_t dev = nullptr;
    if (!ensureI2cDevice(static_cast<uint8_t>(addr), dev)) {
        return trypillia_val_number(-1);
    }
    uint8_t regByte = static_cast<uint8_t>(reg);
    uint8_t outByte = 0;
    esp_err_t err = i2c_master_transmit_receive(dev, &regByte, 1, &outByte, 1, 200);
    i2c_master_bus_rm_device(dev);
    return trypillia_val_number(err == ESP_OK ? outByte : -1);
}

trypillia_val_t halWifiConnect(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *ssid = (argc == 2) ? asString(argv[0]) : nullptr;
    const char *pass = (argc == 2) ? asString(argv[1]) : nullptr;
    if (!ssid || !pass) {
        return trypillia_val_bool(0);
    }
    ensureWifiInit();
    wifi_config_t wcfg{};
    std::strncpy(reinterpret_cast<char *>(wcfg.sta.ssid), ssid, sizeof(wcfg.sta.ssid) - 1);
    std::strncpy(reinterpret_cast<char *>(wcfg.sta.password), pass, sizeof(wcfg.sta.password) - 1);
    s_wifiStatus = 1;
    s_wifiRetries = 0;
    s_wifiIp[0] = '\0';
    xEventGroupClearBits(s_wifiEvents, kWifiConnectedBit | kWifiFailBit);
    esp_wifi_set_mode(WIFI_MODE_STA);
    esp_wifi_set_config(WIFI_IF_STA, &wcfg);
    esp_wifi_start();
    EventBits_t bits = xEventGroupWaitBits(s_wifiEvents, kWifiConnectedBit | kWifiFailBit,
                                           pdFALSE, pdFALSE, pdMS_TO_TICKS(10000));
    return trypillia_val_bool((bits & kWifiConnectedBit) != 0 ? 1 : 0);
}

trypillia_val_t halWifiIp(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    return trypillia_val_string(s_wifiIp);
}

trypillia_val_t halWifiStatus(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    return trypillia_val_number(s_wifiStatus);
}

trypillia_val_t halWifiDisconnect(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (!s_wifiInit) {
        return trypillia_val_bool(0);
    }
    s_wifiStatus = 0;
    s_wifiIp[0] = '\0';
    return trypillia_val_bool(esp_wifi_disconnect() == ESP_OK ? 1 : 0);
}

trypillia_val_t halSysFreeHeap(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    return trypillia_val_number(static_cast<double>(esp_get_free_heap_size()));
}

trypillia_val_t halSysUptimeMs(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    return trypillia_val_number(static_cast<double>(esp_timer_get_time() / 1000LL));
}

trypillia_val_t halSysReboot(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    esp_restart();
    return trypillia_val_nil();
}

trypillia_val_t halSysDeepSleepMs(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    double ms = 0;
    if (argc == 1 && asNumber(argv[0], ms) && ms >= 0) {
        esp_deep_sleep(static_cast<uint64_t>(ms) * 1000ULL);
    }
    return trypillia_val_nil();
}

#else // Host deterministic mock HAL

MockHalState s_mockState;
const auto s_bootTime = std::chrono::steady_clock::now();
char s_mockIpBuf[64] = "";

trypillia_val_t halGpioMode(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, mode = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], mode) ||
        pin < 0 || static_cast<size_t>(pin) >= s_mockState.gpioModes.size()) {
        return trypillia_val_bool(0);
    }
    s_mockState.gpioModes[static_cast<size_t>(pin)] = mode;
    return trypillia_val_bool(1);
}

trypillia_val_t halGpioWrite(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, level = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], level) ||
        pin < 0 || static_cast<size_t>(pin) >= s_mockState.gpioLevels.size()) {
        return trypillia_val_bool(0);
    }
    s_mockState.gpioLevels[static_cast<size_t>(pin)] = level ? 1 : 0;
    return trypillia_val_bool(1);
}

trypillia_val_t halGpioRead(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0;
    if (argc != 1 || !asInt(argv[0], pin) ||
        pin < 0 || static_cast<size_t>(pin) >= s_mockState.gpioLevels.size()) {
        return trypillia_val_number(-1);
    }
    return trypillia_val_number(s_mockState.gpioLevels[static_cast<size_t>(pin)]);
}

trypillia_val_t halPwmSetup(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0, pin = 0, freq = 0, bits = 0;
    if (argc != 4 || !asInt(argv[0], ch) || !asInt(argv[1], pin) ||
        !asInt(argv[2], freq) || !asInt(argv[3], bits) ||
        ch < 0 || static_cast<size_t>(ch) >= s_mockState.pwmPin.size() || freq <= 0 || bits < 1) {
        return trypillia_val_bool(0);
    }
    size_t idx = static_cast<size_t>(ch);
    s_mockState.pwmPin[idx] = pin;
    s_mockState.pwmFreq[idx] = freq;
    s_mockState.pwmRes[idx] = bits;
    s_mockState.pwmActive[idx] = true;
    return trypillia_val_bool(1);
}

trypillia_val_t halPwmDuty(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0, duty = 0;
    if (argc != 2 || !asInt(argv[0], ch) || !asInt(argv[1], duty) ||
        ch < 0 || static_cast<size_t>(ch) >= s_mockState.pwmDuty.size() || duty < 0) {
        return trypillia_val_bool(0);
    }
    s_mockState.pwmDuty[static_cast<size_t>(ch)] = duty;
    return trypillia_val_bool(1);
}

trypillia_val_t halPwmStop(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0;
    if (argc != 1 || !asInt(argv[0], ch) ||
        ch < 0 || static_cast<size_t>(ch) >= s_mockState.pwmActive.size()) {
        return trypillia_val_bool(0);
    }
    s_mockState.pwmActive[static_cast<size_t>(ch)] = false;
    s_mockState.pwmDuty[static_cast<size_t>(ch)] = 0;
    return trypillia_val_bool(1);
}

trypillia_val_t halAdcRead(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0;
    if (argc != 1 || !asInt(argv[0], ch) ||
        ch < 0 || static_cast<size_t>(ch) >= s_mockState.adcValues.size()) {
        return trypillia_val_number(-1);
    }
    return trypillia_val_number(s_mockState.adcValues[static_cast<size_t>(ch)]);
}

trypillia_val_t halI2cInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int sda = 0, scl = 0, freq = 0;
    if (argc != 3 || !asInt(argv[0], sda) || !asInt(argv[1], scl) || !asInt(argv[2], freq) ||
        sda < 0 || scl < 0 || freq <= 0) {
        return trypillia_val_bool(0);
    }
    s_mockState.i2cInitialized = true;
    s_mockState.i2cSda = sda;
    s_mockState.i2cScl = scl;
    s_mockState.i2cFreq = freq;
    return trypillia_val_bool(1);
}

trypillia_val_t halI2cWriteReg(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0, reg = 0, val = 0;
    if (!s_mockState.i2cInitialized || argc != 3 ||
        !asInt(argv[0], addr) || !asInt(argv[1], reg) || !asInt(argv[2], val)) {
        return trypillia_val_bool(0);
    }
    uint16_t key = static_cast<uint16_t>(((addr & 0xff) << 8) | (reg & 0xff));
    s_mockState.i2cRegs[key] = static_cast<uint8_t>(val & 0xff);
    return trypillia_val_bool(1);
}

trypillia_val_t halI2cReadReg(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0, reg = 0;
    if (!s_mockState.i2cInitialized || argc != 2 || !asInt(argv[0], addr) || !asInt(argv[1], reg)) {
        return trypillia_val_number(-1);
    }
    uint16_t key = static_cast<uint16_t>(((addr & 0xff) << 8) | (reg & 0xff));
    auto it = s_mockState.i2cRegs.find(key);
    return trypillia_val_number(it == s_mockState.i2cRegs.end() ? 0 : it->second);
}

trypillia_val_t halWifiConnect(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *ssid = (argc == 2) ? asString(argv[0]) : nullptr;
    const char *pass = (argc == 2) ? asString(argv[1]) : nullptr;
    if (!ssid || !pass || ssid[0] == '\0') {
        return trypillia_val_bool(0);
    }
    s_mockState.wifiSsid = ssid;
    s_mockState.wifiIp = "192.168.4.2";
    s_mockState.wifiStatus = 2;
    return trypillia_val_bool(1);
}

trypillia_val_t halWifiIp(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    std::strncpy(s_mockIpBuf, s_mockState.wifiIp.c_str(), sizeof(s_mockIpBuf) - 1);
    s_mockIpBuf[sizeof(s_mockIpBuf) - 1] = '\0';
    return trypillia_val_string(s_mockIpBuf);
}

trypillia_val_t halWifiStatus(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    return trypillia_val_number(s_mockState.wifiStatus);
}

trypillia_val_t halWifiDisconnect(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    s_mockState.wifiStatus = 0;
    s_mockState.wifiIp.clear();
    return trypillia_val_bool(1);
}

trypillia_val_t halSysFreeHeap(trypillia_vm_t *vm, int, const trypillia_val_t *, void *) {
    size_t used = vm ? trypillia_heap_estimate(vm) : 0;
    return trypillia_val_number(static_cast<double>(used < 262144 ? 262144 - used : 0));
}

trypillia_val_t halSysUptimeMs(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - s_bootTime).count();
    return trypillia_val_number(static_cast<double>(ms));
}

trypillia_val_t halSysReboot(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    ++s_mockState.rebootCount;
    return trypillia_val_nil();
}

trypillia_val_t halSysDeepSleepMs(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    double ms = 0;
    if (argc == 1 && asNumber(argv[0], ms) && ms >= 0) {
        s_mockState.lastDeepSleepMs = static_cast<uint64_t>(ms);
    }
    return trypillia_val_nil();
}

#endif // ESP_PLATFORM

} // namespace

#ifndef ESP_PLATFORM
MockHalState &mockHalState() {
    return s_mockState;
}

void resetMockHal() {
    s_mockState = MockHalState{};
}
#endif

void registerEspHal(trypillia_vm_t *vm) {
    if (!vm) {
        return;
    }
    trypillia_register_native(vm, "gpio_mode", 2, &halGpioMode, nullptr);
    trypillia_register_native(vm, "gpio_write", 2, &halGpioWrite, nullptr);
    trypillia_register_native(vm, "gpio_read", 1, &halGpioRead, nullptr);

    trypillia_register_native(vm, "pwm_setup", 4, &halPwmSetup, nullptr);
    trypillia_register_native(vm, "pwm_duty", 2, &halPwmDuty, nullptr);
    trypillia_register_native(vm, "pwm_stop", 1, &halPwmStop, nullptr);

    trypillia_register_native(vm, "adc_read", 1, &halAdcRead, nullptr);

    trypillia_register_native(vm, "i2c_init", 3, &halI2cInit, nullptr);
    trypillia_register_native(vm, "i2c_write_reg", 3, &halI2cWriteReg, nullptr);
    trypillia_register_native(vm, "i2c_read_reg", 2, &halI2cReadReg, nullptr);

    trypillia_register_native(vm, "wifi_connect", 2, &halWifiConnect, nullptr);
    trypillia_register_native(vm, "wifi_ip", 0, &halWifiIp, nullptr);
    trypillia_register_native(vm, "wifi_status", 0, &halWifiStatus, nullptr);
    trypillia_register_native(vm, "wifi_disconnect", 0, &halWifiDisconnect, nullptr);

    trypillia_register_native(vm, "sys_free_heap", 0, &halSysFreeHeap, nullptr);
    trypillia_register_native(vm, "sys_uptime_ms", 0, &halSysUptimeMs, nullptr);
    trypillia_register_native(vm, "sys_reboot", 0, &halSysReboot, nullptr);
    trypillia_register_native(vm, "sys_deep_sleep_ms", 1, &halSysDeepSleepMs, nullptr);
}

} // namespace trypillia::esp32
