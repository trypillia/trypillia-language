#include "EspHal.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>

#ifdef ESP_PLATFORM
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "driver/rmt_tx.h"
#include "driver/spi_master.h"
#include "driver/uart.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_rom_sys.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "nvs.h"
#include "soc/soc_caps.h"
#if SOC_DAC_SUPPORTED
#include "driver/dac_oneshot.h"
#endif
#endif

namespace trypillia::esp32 {

namespace {

constexpr size_t kMaxTransferBytes = 512;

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

std::vector<uint8_t> s_retBytes;
char s_retString[513] = "";

#ifdef ESP_PLATFORM

constexpr int kWifiConnectedBit = BIT0;
constexpr int kWifiFailBit = BIT1;

bool s_adcReady = false;
adc_oneshot_unit_handle_t s_adcHandle = nullptr;

bool s_i2cReady = false;
i2c_master_bus_handle_t s_i2cBus = nullptr;
uint32_t s_i2cFreq = 100000;

bool s_uartInstalled[SOC_UART_HP_NUM]{};

bool s_spiReady = false;
spi_device_handle_t s_spiDev = nullptr;

bool s_neoReady = false;
rmt_channel_handle_t s_neoChan = nullptr;
rmt_encoder_handle_t s_neoEncoder = nullptr;
std::vector<uint8_t> s_neoBuf; // GRB order for WS2812

#if SOC_DAC_SUPPORTED
bool s_dacReady[2]{};
dac_oneshot_handle_t s_dacHandles[2]{};
#endif

QueueHandle_t s_irqQueue = nullptr;
bool s_isrServiceInstalled = false;

bool s_wifiInit = false;
EventGroupHandle_t s_wifiEvents = nullptr;
int s_wifiStatus = 0; // 0=disconnected, 1=connecting, 2=connected
char s_wifiIp[32] = "";
int s_wifiRetries = 0;

void IRAM_ATTR gpioIrqHandler(void *arg) {
    int pin = static_cast<int>(reinterpret_cast<intptr_t>(arg));
    BaseType_t woken = pdFALSE;
    if (s_irqQueue) {
        xQueueSendFromISR(s_irqQueue, &pin, &woken);
        if (woken) {
            portYIELD_FROM_ISR();
        }
    }
}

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
    devCfg.scl_speed_hz = s_i2cFreq;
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
    s_i2cFreq = static_cast<uint32_t>(freq);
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

trypillia_val_t halI2cWriteBytes(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0;
    if (argc != 2 || !asInt(argv[0], addr) || argv[1].type != TRYPILLIA_VAL_BYTES) {
        return trypillia_val_bool(0);
    }
    if (argv[1].as.bytes.len == 0) {
        return trypillia_val_bool(s_i2cReady ? 1 : 0);
    }
    i2c_master_dev_handle_t dev = nullptr;
    if (!ensureI2cDevice(static_cast<uint8_t>(addr), dev)) {
        return trypillia_val_bool(0);
    }
    esp_err_t err = i2c_master_transmit(dev, argv[1].as.bytes.data, argv[1].as.bytes.len, 300);
    i2c_master_bus_rm_device(dev);
    return trypillia_val_bool(err == ESP_OK ? 1 : 0);
}

trypillia_val_t halI2cReadBytes(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0, count = 0;
    if (argc != 2 || !asInt(argv[0], addr) || !asInt(argv[1], count) ||
        count < 0 || static_cast<size_t>(count) > kMaxTransferBytes) {
        return trypillia_val_nil();
    }
    if (count == 0) {
        s_retBytes.clear();
        return trypillia_val_bytes(nullptr, 0);
    }
    i2c_master_dev_handle_t dev = nullptr;
    if (!ensureI2cDevice(static_cast<uint8_t>(addr), dev)) {
        return trypillia_val_nil();
    }
    s_retBytes.assign(static_cast<size_t>(count), 0);
    esp_err_t err = i2c_master_receive(dev, s_retBytes.data(), s_retBytes.size(), 300);
    i2c_master_bus_rm_device(dev);
    if (err != ESP_OK) {
        return trypillia_val_nil();
    }
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halI2cScan(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    s_retBytes.clear();
    if (!s_i2cReady || !s_i2cBus) {
        return trypillia_val_bytes(nullptr, 0);
    }
    for (uint8_t addr = 0x08; addr <= 0x77; ++addr) {
        if (i2c_master_probe(s_i2cBus, addr, 25) == ESP_OK) {
            s_retBytes.push_back(addr);
        }
    }
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halUartInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0, tx = 0, rx = 0, baud = 0;
    if (argc != 4 || !asInt(argv[0], port) || !asInt(argv[1], tx) ||
        !asInt(argv[2], rx) || !asInt(argv[3], baud) ||
        port < 1 || port >= SOC_UART_HP_NUM || baud <= 0) {
        return trypillia_val_bool(0);
    }
    uart_port_t uport = static_cast<uart_port_t>(port);
    if (s_uartInstalled[port]) {
        uart_driver_delete(uport);
        s_uartInstalled[port] = false;
    }
    uart_config_t ucfg{};
    ucfg.baud_rate = baud;
    ucfg.data_bits = UART_DATA_8_BITS;
    ucfg.parity = UART_PARITY_DISABLE;
    ucfg.stop_bits = UART_STOP_BITS_1;
    ucfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    ucfg.source_clk = UART_SCLK_DEFAULT;
    if (uart_driver_install(uport, 1024, 0, 0, nullptr, 0) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    if (uart_param_config(uport, &ucfg) != ESP_OK ||
        uart_set_pin(uport, tx, rx, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE) != ESP_OK) {
        uart_driver_delete(uport);
        return trypillia_val_bool(0);
    }
    s_uartInstalled[port] = true;
    return trypillia_val_bool(1);
}

trypillia_val_t halUartWrite(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0;
    if (argc != 2 || !asInt(argv[0], port) || port < 1 || port >= SOC_UART_HP_NUM || !s_uartInstalled[port]) {
        return trypillia_val_number(-1);
    }
    uart_port_t uport = static_cast<uart_port_t>(port);
    if (argv[1].type == TRYPILLIA_VAL_STRING && argv[1].as.string) {
        size_t len = std::strlen(argv[1].as.string);
        return trypillia_val_number(uart_write_bytes(uport, argv[1].as.string, len));
    }
    if (argv[1].type == TRYPILLIA_VAL_BYTES) {
        if (argv[1].as.bytes.len == 0) {
            return trypillia_val_number(0);
        }
        return trypillia_val_number(uart_write_bytes(uport, argv[1].as.bytes.data, argv[1].as.bytes.len));
    }
    return trypillia_val_number(-1);
}

trypillia_val_t halUartRead(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0, maxLen = 0, timeoutMs = 0;
    if (argc != 3 || !asInt(argv[0], port) || !asInt(argv[1], maxLen) || !asInt(argv[2], timeoutMs) ||
        port < 1 || port >= SOC_UART_HP_NUM || !s_uartInstalled[port] || maxLen <= 0 || timeoutMs < 0) {
        s_retString[0] = '\0';
        return trypillia_val_string(s_retString);
    }
    size_t want = std::min(static_cast<size_t>(maxLen), kMaxTransferBytes);
    int got = uart_read_bytes(static_cast<uart_port_t>(port), s_retString, want, pdMS_TO_TICKS(timeoutMs));
    s_retString[got > 0 ? got : 0] = '\0';
    return trypillia_val_string(s_retString);
}

trypillia_val_t halUartReadBytes(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0, maxLen = 0, timeoutMs = 0;
    s_retBytes.clear();
    if (argc != 3 || !asInt(argv[0], port) || !asInt(argv[1], maxLen) || !asInt(argv[2], timeoutMs) ||
        port < 1 || port >= SOC_UART_HP_NUM || !s_uartInstalled[port] || maxLen <= 0 || timeoutMs < 0) {
        return trypillia_val_bytes(nullptr, 0);
    }
    size_t want = std::min(static_cast<size_t>(maxLen), kMaxTransferBytes);
    s_retBytes.resize(want);
    int got = uart_read_bytes(static_cast<uart_port_t>(port), s_retBytes.data(), want, pdMS_TO_TICKS(timeoutMs));
    s_retBytes.resize(got > 0 ? static_cast<size_t>(got) : 0);
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halUartDeinit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0;
    if (argc != 1 || !asInt(argv[0], port) || port < 1 || port >= SOC_UART_HP_NUM || !s_uartInstalled[port]) {
        return trypillia_val_bool(0);
    }
    s_uartInstalled[port] = false;
    return trypillia_val_bool(uart_driver_delete(static_cast<uart_port_t>(port)) == ESP_OK ? 1 : 0);
}

trypillia_val_t halSpiInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int mosi = 0, miso = 0, sclk = 0, cs = 0, freq = 0;
    if (argc != 5 || !asInt(argv[0], mosi) || !asInt(argv[1], miso) ||
        !asInt(argv[2], sclk) || !asInt(argv[3], cs) || !asInt(argv[4], freq) ||
        sclk < 0 || freq <= 0) {
        return trypillia_val_bool(0);
    }
    if (s_spiReady) {
        if (s_spiDev) {
            spi_bus_remove_device(s_spiDev);
            s_spiDev = nullptr;
        }
        spi_bus_free(SPI2_HOST);
        s_spiReady = false;
    }
    spi_bus_config_t buscfg{};
    buscfg.mosi_io_num = mosi;
    buscfg.miso_io_num = miso;
    buscfg.sclk_io_num = sclk;
    buscfg.quadwp_io_num = -1;
    buscfg.quadhd_io_num = -1;
    buscfg.max_transfer_sz = static_cast<int>(kMaxTransferBytes);
    if (spi_bus_initialize(SPI2_HOST, &buscfg, SPI_DMA_CH_AUTO) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    spi_device_interface_config_t devcfg{};
    devcfg.mode = 0;
    devcfg.clock_speed_hz = freq;
    devcfg.spics_io_num = cs;
    devcfg.queue_size = 2;
    if (spi_bus_add_device(SPI2_HOST, &devcfg, &s_spiDev) != ESP_OK) {
        spi_bus_free(SPI2_HOST);
        return trypillia_val_bool(0);
    }
    s_spiReady = true;
    return trypillia_val_bool(1);
}

trypillia_val_t halSpiTransfer(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    if (!s_spiReady || !s_spiDev || argc != 1 || argv[0].type != TRYPILLIA_VAL_BYTES ||
        argv[0].as.bytes.len > kMaxTransferBytes) {
        return trypillia_val_nil();
    }
    size_t len = argv[0].as.bytes.len;
    if (len == 0) {
        s_retBytes.clear();
        return trypillia_val_bytes(nullptr, 0);
    }
    s_retBytes.assign(len, 0);
    spi_transaction_t t{};
    t.length = len * 8;
    t.tx_buffer = argv[0].as.bytes.data;
    t.rx_buffer = s_retBytes.data();
    if (spi_device_transmit(s_spiDev, &t) != ESP_OK) {
        return trypillia_val_nil();
    }
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halSpiDeinit(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (!s_spiReady) {
        return trypillia_val_bool(0);
    }
    if (s_spiDev) {
        spi_bus_remove_device(s_spiDev);
        s_spiDev = nullptr;
    }
    s_spiReady = false;
    return trypillia_val_bool(spi_bus_free(SPI2_HOST) == ESP_OK ? 1 : 0);
}

trypillia_val_t halNeoInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, count = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], count) ||
        pin < 0 || count < 1 || count > 256) {
        return trypillia_val_bool(0);
    }
    if (s_neoReady) {
        if (s_neoChan) {
            rmt_disable(s_neoChan);
            rmt_del_channel(s_neoChan);
            s_neoChan = nullptr;
        }
        if (s_neoEncoder) {
            rmt_del_encoder(s_neoEncoder);
            s_neoEncoder = nullptr;
        }
        s_neoReady = false;
    }
    rmt_tx_channel_config_t txCfg{};
    txCfg.gpio_num = static_cast<gpio_num_t>(pin);
    txCfg.clk_src = RMT_CLK_SRC_DEFAULT;
    txCfg.resolution_hz = 10000000; // 100 ns/tick
    txCfg.mem_block_symbols = SOC_RMT_MEM_WORDS_PER_CHANNEL;
    txCfg.trans_queue_depth = 4;
    if (rmt_new_tx_channel(&txCfg, &s_neoChan) != ESP_OK) {
        return trypillia_val_bool(0);
    }

    rmt_bytes_encoder_config_t encCfg{};
    encCfg.bit0.duration0 = 3;
    encCfg.bit0.level0 = 1;
    encCfg.bit0.duration1 = 9;
    encCfg.bit0.level1 = 0;
    encCfg.bit1.duration0 = 9;
    encCfg.bit1.level0 = 1;
    encCfg.bit1.duration1 = 3;
    encCfg.bit1.level1 = 0;
    encCfg.flags.msb_first = 1;
    if (rmt_new_bytes_encoder(&encCfg, &s_neoEncoder) != ESP_OK || rmt_enable(s_neoChan) != ESP_OK) {
        if (s_neoEncoder) {
            rmt_del_encoder(s_neoEncoder);
            s_neoEncoder = nullptr;
        }
        rmt_del_channel(s_neoChan);
        s_neoChan = nullptr;
        return trypillia_val_bool(0);
    }
    s_neoBuf.assign(static_cast<size_t>(count) * 3, 0);
    s_neoReady = true;
    return trypillia_val_bool(1);
}

trypillia_val_t halNeoSet(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int idx = 0, r = 0, g = 0, b = 0;
    if (!s_neoReady || argc != 4 || !asInt(argv[0], idx) ||
        !asInt(argv[1], r) || !asInt(argv[2], g) || !asInt(argv[3], b) ||
        idx < 0 || static_cast<size_t>(idx) * 3 + 2 >= s_neoBuf.size()) {
        return trypillia_val_bool(0);
    }
    size_t off = static_cast<size_t>(idx) * 3;
    // WS2812 expects GRB byte order.
    s_neoBuf[off] = static_cast<uint8_t>(std::clamp(g, 0, 255));
    s_neoBuf[off + 1] = static_cast<uint8_t>(std::clamp(r, 0, 255));
    s_neoBuf[off + 2] = static_cast<uint8_t>(std::clamp(b, 0, 255));
    return trypillia_val_bool(1);
}

trypillia_val_t halNeoClear(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    std::fill(s_neoBuf.begin(), s_neoBuf.end(), 0);
    return trypillia_val_bool(s_neoReady ? 1 : 0);
}

trypillia_val_t halNeoShow(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (!s_neoReady || !s_neoChan || !s_neoEncoder || s_neoBuf.empty()) {
        return trypillia_val_bool(0);
    }
    rmt_transmit_config_t txCfg{};
    txCfg.loop_count = 0;
    if (rmt_transmit(s_neoChan, s_neoEncoder, s_neoBuf.data(), s_neoBuf.size(), &txCfg) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    if (rmt_tx_wait_all_done(s_neoChan, 200) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    esp_rom_delay_us(80);
    return trypillia_val_bool(1);
}

trypillia_val_t halNvsSetStr(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 2) ? asString(argv[0]) : nullptr;
    const char *val = (argc == 2) ? asString(argv[1]) : nullptr;
    if (!key || !key[0] || !val) {
        return trypillia_val_bool(0);
    }
    nvs_handle_t h = 0;
    if (nvs_open("trypillia", NVS_READWRITE, &h) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    esp_err_t err = nvs_set_str(h, key, val);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return trypillia_val_bool(err == ESP_OK ? 1 : 0);
}

trypillia_val_t halNvsGetStr(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    s_retString[0] = '\0';
    const char *key = (argc == 1) ? asString(argv[0]) : nullptr;
    if (!key || !key[0]) {
        return trypillia_val_string(s_retString);
    }
    nvs_handle_t h = 0;
    if (nvs_open("trypillia", NVS_READONLY, &h) != ESP_OK) {
        return trypillia_val_string(s_retString);
    }
    size_t len = sizeof(s_retString);
    if (nvs_get_str(h, key, s_retString, &len) != ESP_OK) {
        s_retString[0] = '\0';
    }
    nvs_close(h);
    return trypillia_val_string(s_retString);
}

trypillia_val_t halNvsSetInt(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 2) ? asString(argv[0]) : nullptr;
    double val = 0;
    if (!key || !key[0] || !asNumber(argv[1], val)) {
        return trypillia_val_bool(0);
    }
    nvs_handle_t h = 0;
    if (nvs_open("trypillia", NVS_READWRITE, &h) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    esp_err_t err = nvs_set_i64(h, key, static_cast<int64_t>(val));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return trypillia_val_bool(err == ESP_OK ? 1 : 0);
}

trypillia_val_t halNvsGetInt(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 1) ? asString(argv[0]) : nullptr;
    if (!key || !key[0]) {
        return trypillia_val_nil();
    }
    nvs_handle_t h = 0;
    if (nvs_open("trypillia", NVS_READONLY, &h) != ESP_OK) {
        return trypillia_val_nil();
    }
    int64_t out = 0;
    esp_err_t err = nvs_get_i64(h, key, &out);
    nvs_close(h);
    return (err == ESP_OK) ? trypillia_val_number(static_cast<double>(out)) : trypillia_val_nil();
}

trypillia_val_t halNvsErase(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 1) ? asString(argv[0]) : nullptr;
    if (!key || !key[0]) {
        return trypillia_val_bool(0);
    }
    nvs_handle_t h = 0;
    if (nvs_open("trypillia", NVS_READWRITE, &h) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    esp_err_t err = nvs_erase_key(h, key);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return trypillia_val_bool(err == ESP_OK ? 1 : 0);
}

trypillia_val_t halDacWrite(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
#if SOC_DAC_SUPPORTED
    int ch = 0, val = 0;
    if (argc != 2 || !asInt(argv[0], ch) || !asInt(argv[1], val) || ch < 0 || ch > 1) {
        return trypillia_val_bool(0);
    }
    if (!s_dacReady[ch]) {
        dac_oneshot_config_t dcfg{};
        dcfg.chan_id = (ch == 0) ? DAC_CHAN_0 : DAC_CHAN_1;
        if (dac_oneshot_new_channel(&dcfg, &s_dacHandles[ch]) != ESP_OK) {
            return trypillia_val_bool(0);
        }
        s_dacReady[ch] = true;
    }
    uint8_t byteVal = static_cast<uint8_t>(std::clamp(val, 0, 255));
    return trypillia_val_bool(dac_oneshot_output_voltage(s_dacHandles[ch], byteVal) == ESP_OK ? 1 : 0);
#else
    (void)argc;
    (void)argv;
    return trypillia_val_bool(0);
#endif
}

trypillia_val_t halGpioIrqAttach(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, edge = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], edge) || pin < 0 || edge < 1 || edge > 3) {
        return trypillia_val_bool(0);
    }
    if (!s_irqQueue) {
        s_irqQueue = xQueueCreate(32, sizeof(int));
        if (!s_irqQueue) {
            return trypillia_val_bool(0);
        }
    }
    if (!s_isrServiceInstalled) {
        esp_err_t err = gpio_install_isr_service(0);
        if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
            return trypillia_val_bool(0);
        }
        s_isrServiceInstalled = true;
    }
    gpio_num_t gpin = static_cast<gpio_num_t>(pin);
    gpio_int_type_t intr = GPIO_INTR_ANYEDGE;
    if (edge == 1) intr = GPIO_INTR_POSEDGE;
    else if (edge == 2) intr = GPIO_INTR_NEGEDGE;

    gpio_set_intr_type(gpin, intr);
    gpio_isr_handler_remove(gpin);
    if (gpio_isr_handler_add(gpin, &gpioIrqHandler, reinterpret_cast<void *>(static_cast<intptr_t>(pin))) != ESP_OK) {
        return trypillia_val_bool(0);
    }
    return trypillia_val_bool(gpio_intr_enable(gpin) == ESP_OK ? 1 : 0);
}

trypillia_val_t halGpioIrqDetach(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0;
    if (argc != 1 || !asInt(argv[0], pin) || pin < 0) {
        return trypillia_val_bool(0);
    }
    gpio_num_t gpin = static_cast<gpio_num_t>(pin);
    gpio_intr_disable(gpin);
    gpio_isr_handler_remove(gpin);
    gpio_set_intr_type(gpin, GPIO_INTR_DISABLE);
    return trypillia_val_bool(1);
}

trypillia_val_t halGpioIrqPoll(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (!s_irqQueue) {
        return trypillia_val_number(-1);
    }
    int pin = -1;
    if (xQueueReceive(s_irqQueue, &pin, 0) == pdTRUE) {
        return trypillia_val_number(pin);
    }
    return trypillia_val_number(-1);
}

trypillia_val_t halWifiConnect(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *ssid = (argc == 2) ? asString(argv[0]) : nullptr;
    const char *pass = (argc == 2) ? asString(argv[1]) : nullptr;
    if (!ssid || !pass) {
        return trypillia_val_bool(0);
    }
    ensureWifiInit();
    wifi_config_t wcfg{};
    std::snprintf(reinterpret_cast<char *>(wcfg.sta.ssid), sizeof(wcfg.sta.ssid), "%s", ssid);
    std::snprintf(reinterpret_cast<char *>(wcfg.sta.password), sizeof(wcfg.sta.password), "%s", pass);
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

trypillia_val_t halI2cWriteBytes(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0;
    if (!s_mockState.i2cInitialized || argc != 2 || !asInt(argv[0], addr) ||
        argv[1].type != TRYPILLIA_VAL_BYTES) {
        return trypillia_val_bool(0);
    }
    uint8_t a = static_cast<uint8_t>(addr & 0xff);
    auto &dst = s_mockState.i2cLastWritten[a];
    dst.assign(argv[1].as.bytes.data, argv[1].as.bytes.data + argv[1].as.bytes.len);
    return trypillia_val_bool(1);
}

trypillia_val_t halI2cReadBytes(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int addr = 0, count = 0;
    if (!s_mockState.i2cInitialized || argc != 2 || !asInt(argv[0], addr) ||
        !asInt(argv[1], count) || count < 0 || static_cast<size_t>(count) > kMaxTransferBytes) {
        return trypillia_val_nil();
    }
    s_retBytes.assign(static_cast<size_t>(count), 0);
    auto it = s_mockState.i2cReadData.find(static_cast<uint8_t>(addr & 0xff));
    if (it != s_mockState.i2cReadData.end()) {
        size_t n = std::min(s_retBytes.size(), it->second.size());
        std::copy_n(it->second.begin(), n, s_retBytes.begin());
    }
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halI2cScan(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (!s_mockState.i2cInitialized) {
        return trypillia_val_bytes(nullptr, 0);
    }
    s_retBytes = s_mockState.i2cProbeAddrs;
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halUartInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0, tx = 0, rx = 0, baud = 0;
    if (argc != 4 || !asInt(argv[0], port) || !asInt(argv[1], tx) ||
        !asInt(argv[2], rx) || !asInt(argv[3], baud) || port < 1 || port > 2 || baud <= 0) {
        return trypillia_val_bool(0);
    }
    size_t idx = static_cast<size_t>(port);
    s_mockState.uartActive[idx] = true;
    s_mockState.uartTxPin[idx] = tx;
    s_mockState.uartRxPin[idx] = rx;
    s_mockState.uartBaud[idx] = baud;
    return trypillia_val_bool(1);
}

trypillia_val_t halUartWrite(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0;
    if (argc != 2 || !asInt(argv[0], port) || port < 1 || port > 2 ||
        !s_mockState.uartActive[static_cast<size_t>(port)]) {
        return trypillia_val_number(-1);
    }
    auto &buf = s_mockState.uartTxBuf[static_cast<size_t>(port)];
    if (argv[1].type == TRYPILLIA_VAL_STRING && argv[1].as.string) {
        size_t len = std::strlen(argv[1].as.string);
        buf.insert(buf.end(), argv[1].as.string, argv[1].as.string + len);
        return trypillia_val_number(static_cast<double>(len));
    }
    if (argv[1].type == TRYPILLIA_VAL_BYTES) {
        buf.insert(buf.end(), argv[1].as.bytes.data, argv[1].as.bytes.data + argv[1].as.bytes.len);
        return trypillia_val_number(static_cast<double>(argv[1].as.bytes.len));
    }
    return trypillia_val_number(-1);
}

trypillia_val_t halUartRead(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0, maxLen = 0, timeoutMs = 0;
    s_retString[0] = '\0';
    if (argc != 3 || !asInt(argv[0], port) || !asInt(argv[1], maxLen) || !asInt(argv[2], timeoutMs) ||
        port < 1 || port > 2 || !s_mockState.uartActive[static_cast<size_t>(port)] || maxLen <= 0 || timeoutMs < 0) {
        return trypillia_val_string(s_retString);
    }
    auto &rx = s_mockState.uartRxBuf[static_cast<size_t>(port)];
    size_t n = std::min({rx.size(), static_cast<size_t>(maxLen), kMaxTransferBytes});
    if (n > 0) {
        std::memcpy(s_retString, rx.data(), n);
        rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(n));
    }
    s_retString[n] = '\0';
    return trypillia_val_string(s_retString);
}

trypillia_val_t halUartReadBytes(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0, maxLen = 0, timeoutMs = 0;
    s_retBytes.clear();
    if (argc != 3 || !asInt(argv[0], port) || !asInt(argv[1], maxLen) || !asInt(argv[2], timeoutMs) ||
        port < 1 || port > 2 || !s_mockState.uartActive[static_cast<size_t>(port)] || maxLen <= 0 || timeoutMs < 0) {
        return trypillia_val_bytes(nullptr, 0);
    }
    auto &rx = s_mockState.uartRxBuf[static_cast<size_t>(port)];
    size_t n = std::min({rx.size(), static_cast<size_t>(maxLen), kMaxTransferBytes});
    if (n > 0) {
        s_retBytes.assign(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(n));
        rx.erase(rx.begin(), rx.begin() + static_cast<std::ptrdiff_t>(n));
    }
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halUartDeinit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int port = 0;
    if (argc != 1 || !asInt(argv[0], port) || port < 1 || port > 2 ||
        !s_mockState.uartActive[static_cast<size_t>(port)]) {
        return trypillia_val_bool(0);
    }
    s_mockState.uartActive[static_cast<size_t>(port)] = false;
    return trypillia_val_bool(1);
}

trypillia_val_t halSpiInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int mosi = 0, miso = 0, sclk = 0, cs = 0, freq = 0;
    if (argc != 5 || !asInt(argv[0], mosi) || !asInt(argv[1], miso) ||
        !asInt(argv[2], sclk) || !asInt(argv[3], cs) || !asInt(argv[4], freq) || sclk < 0 || freq <= 0) {
        return trypillia_val_bool(0);
    }
    s_mockState.spiInitialized = true;
    s_mockState.spiMosi = mosi;
    s_mockState.spiMiso = miso;
    s_mockState.spiSclk = sclk;
    s_mockState.spiCs = cs;
    s_mockState.spiFreq = freq;
    return trypillia_val_bool(1);
}

trypillia_val_t halSpiTransfer(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    if (!s_mockState.spiInitialized || argc != 1 || argv[0].type != TRYPILLIA_VAL_BYTES ||
        argv[0].as.bytes.len > kMaxTransferBytes) {
        return trypillia_val_nil();
    }
    size_t len = argv[0].as.bytes.len;
    s_mockState.spiLastTx.assign(argv[0].as.bytes.data, argv[0].as.bytes.data + len);
    s_retBytes.assign(len, 0);
    size_t n = std::min(len, s_mockState.spiNextRx.size());
    std::copy_n(s_mockState.spiNextRx.begin(), n, s_retBytes.begin());
    return trypillia_val_bytes(s_retBytes.data(), s_retBytes.size());
}

trypillia_val_t halSpiDeinit(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (!s_mockState.spiInitialized) {
        return trypillia_val_bool(0);
    }
    s_mockState.spiInitialized = false;
    return trypillia_val_bool(1);
}

trypillia_val_t halNeoInit(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, count = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], count) || pin < 0 || count < 1 || count > 256) {
        return trypillia_val_bool(0);
    }
    s_mockState.neoInitialized = true;
    s_mockState.neoPin = pin;
    s_mockState.neoCount = count;
    s_mockState.neoPixels.assign(static_cast<size_t>(count) * 3, 0);
    return trypillia_val_bool(1);
}

trypillia_val_t halNeoSet(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int idx = 0, r = 0, g = 0, b = 0;
    if (!s_mockState.neoInitialized || argc != 4 || !asInt(argv[0], idx) ||
        !asInt(argv[1], r) || !asInt(argv[2], g) || !asInt(argv[3], b) ||
        idx < 0 || idx >= s_mockState.neoCount) {
        return trypillia_val_bool(0);
    }
    size_t off = static_cast<size_t>(idx) * 3;
    s_mockState.neoPixels[off] = static_cast<uint8_t>(std::clamp(r, 0, 255));
    s_mockState.neoPixels[off + 1] = static_cast<uint8_t>(std::clamp(g, 0, 255));
    s_mockState.neoPixels[off + 2] = static_cast<uint8_t>(std::clamp(b, 0, 255));
    return trypillia_val_bool(1);
}

trypillia_val_t halNeoClear(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    std::fill(s_mockState.neoPixels.begin(), s_mockState.neoPixels.end(), 0);
    return trypillia_val_bool(s_mockState.neoInitialized ? 1 : 0);
}

trypillia_val_t halNeoShow(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (!s_mockState.neoInitialized) {
        return trypillia_val_bool(0);
    }
    ++s_mockState.neoShowCount;
    return trypillia_val_bool(1);
}

trypillia_val_t halNvsSetStr(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 2) ? asString(argv[0]) : nullptr;
    const char *val = (argc == 2) ? asString(argv[1]) : nullptr;
    if (!key || !key[0] || !val) {
        return trypillia_val_bool(0);
    }
    s_mockState.nvsStrings[key] = val;
    return trypillia_val_bool(1);
}

trypillia_val_t halNvsGetStr(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    s_retString[0] = '\0';
    const char *key = (argc == 1) ? asString(argv[0]) : nullptr;
    if (key && key[0]) {
        auto it = s_mockState.nvsStrings.find(key);
        if (it != s_mockState.nvsStrings.end()) {
            std::snprintf(s_retString, sizeof(s_retString), "%s", it->second.c_str());
        }
    }
    return trypillia_val_string(s_retString);
}

trypillia_val_t halNvsSetInt(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 2) ? asString(argv[0]) : nullptr;
    double val = 0;
    if (!key || !key[0] || !asNumber(argv[1], val)) {
        return trypillia_val_bool(0);
    }
    s_mockState.nvsInts[key] = static_cast<int64_t>(val);
    return trypillia_val_bool(1);
}

trypillia_val_t halNvsGetInt(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 1) ? asString(argv[0]) : nullptr;
    if (!key || !key[0]) {
        return trypillia_val_nil();
    }
    auto it = s_mockState.nvsInts.find(key);
    if (it == s_mockState.nvsInts.end()) {
        return trypillia_val_nil();
    }
    return trypillia_val_number(static_cast<double>(it->second));
}

trypillia_val_t halNvsErase(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    const char *key = (argc == 1) ? asString(argv[0]) : nullptr;
    if (!key || !key[0]) {
        return trypillia_val_bool(0);
    }
    size_t erased = s_mockState.nvsStrings.erase(key) + s_mockState.nvsInts.erase(key);
    return trypillia_val_bool(erased > 0 ? 1 : 0);
}

trypillia_val_t halDacWrite(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int ch = 0, val = 0;
    if (argc != 2 || !asInt(argv[0], ch) || !asInt(argv[1], val) || ch < 0 || ch > 1) {
        return trypillia_val_bool(0);
    }
    s_mockState.dacValues[static_cast<size_t>(ch)] = std::clamp(val, 0, 255);
    return trypillia_val_bool(1);
}

trypillia_val_t halGpioIrqAttach(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0, edge = 0;
    if (argc != 2 || !asInt(argv[0], pin) || !asInt(argv[1], edge) ||
        pin < 0 || static_cast<size_t>(pin) >= s_mockState.irqEdges.size() || edge < 1 || edge > 3) {
        return trypillia_val_bool(0);
    }
    s_mockState.irqEdges[static_cast<size_t>(pin)] = edge;
    return trypillia_val_bool(1);
}

trypillia_val_t halGpioIrqDetach(trypillia_vm_t *, int argc, const trypillia_val_t *argv, void *) {
    int pin = 0;
    if (argc != 1 || !asInt(argv[0], pin) ||
        pin < 0 || static_cast<size_t>(pin) >= s_mockState.irqEdges.size()) {
        return trypillia_val_bool(0);
    }
    s_mockState.irqEdges[static_cast<size_t>(pin)] = 0;
    return trypillia_val_bool(1);
}

trypillia_val_t halGpioIrqPoll(trypillia_vm_t *, int, const trypillia_val_t *, void *) {
    if (s_mockState.irqQueue.empty()) {
        return trypillia_val_number(-1);
    }
    int pin = s_mockState.irqQueue.front();
    s_mockState.irqQueue.erase(s_mockState.irqQueue.begin());
    return trypillia_val_number(pin);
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
    std::snprintf(s_retString, sizeof(s_retString), "%s", s_mockState.wifiIp.c_str());
    return trypillia_val_string(s_retString);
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

void mockPushGpioIrq(int pin) {
    if (pin >= 0 && static_cast<size_t>(pin) < s_mockState.irqEdges.size() &&
        s_mockState.irqEdges[static_cast<size_t>(pin)] != 0) {
        s_mockState.irqQueue.push_back(pin);
    }
}
#endif

void registerEspHal(trypillia_vm_t *vm) {
    if (!vm) {
        return;
    }
    trypillia_register_native(vm, "gpio_mode", 2, &halGpioMode, nullptr);
    trypillia_register_native(vm, "gpio_write", 2, &halGpioWrite, nullptr);
    trypillia_register_native(vm, "gpio_read", 1, &halGpioRead, nullptr);
    trypillia_register_native(vm, "gpio_irq_attach", 2, &halGpioIrqAttach, nullptr);
    trypillia_register_native(vm, "gpio_irq_detach", 1, &halGpioIrqDetach, nullptr);
    trypillia_register_native(vm, "gpio_irq_poll", 0, &halGpioIrqPoll, nullptr);

    trypillia_register_native(vm, "pwm_setup", 4, &halPwmSetup, nullptr);
    trypillia_register_native(vm, "pwm_duty", 2, &halPwmDuty, nullptr);
    trypillia_register_native(vm, "pwm_stop", 1, &halPwmStop, nullptr);

    trypillia_register_native(vm, "adc_read", 1, &halAdcRead, nullptr);
    trypillia_register_native(vm, "dac_write", 2, &halDacWrite, nullptr);

    trypillia_register_native(vm, "i2c_init", 3, &halI2cInit, nullptr);
    trypillia_register_native(vm, "i2c_write_reg", 3, &halI2cWriteReg, nullptr);
    trypillia_register_native(vm, "i2c_read_reg", 2, &halI2cReadReg, nullptr);
    trypillia_register_native(vm, "i2c_write_bytes", 2, &halI2cWriteBytes, nullptr);
    trypillia_register_native(vm, "i2c_read_bytes", 2, &halI2cReadBytes, nullptr);
    trypillia_register_native(vm, "i2c_scan", 0, &halI2cScan, nullptr);

    trypillia_register_native(vm, "uart_init", 4, &halUartInit, nullptr);
    trypillia_register_native(vm, "uart_write", 2, &halUartWrite, nullptr);
    trypillia_register_native(vm, "uart_read", 3, &halUartRead, nullptr);
    trypillia_register_native(vm, "uart_read_bytes", 3, &halUartReadBytes, nullptr);
    trypillia_register_native(vm, "uart_deinit", 1, &halUartDeinit, nullptr);

    trypillia_register_native(vm, "spi_init", 5, &halSpiInit, nullptr);
    trypillia_register_native(vm, "spi_transfer", 1, &halSpiTransfer, nullptr);
    trypillia_register_native(vm, "spi_deinit", 0, &halSpiDeinit, nullptr);

    trypillia_register_native(vm, "neopixel_init", 2, &halNeoInit, nullptr);
    trypillia_register_native(vm, "neopixel_set", 4, &halNeoSet, nullptr);
    trypillia_register_native(vm, "neopixel_clear", 0, &halNeoClear, nullptr);
    trypillia_register_native(vm, "neopixel_show", 0, &halNeoShow, nullptr);

    trypillia_register_native(vm, "nvs_set_str", 2, &halNvsSetStr, nullptr);
    trypillia_register_native(vm, "nvs_get_str", 1, &halNvsGetStr, nullptr);
    trypillia_register_native(vm, "nvs_set_int", 2, &halNvsSetInt, nullptr);
    trypillia_register_native(vm, "nvs_get_int", 1, &halNvsGetInt, nullptr);
    trypillia_register_native(vm, "nvs_erase", 1, &halNvsErase, nullptr);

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
