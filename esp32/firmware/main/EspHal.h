#ifndef TRYPILLIA_ESP32_HAL_H
#define TRYPILLIA_ESP32_HAL_H

#include "trypillia_embedded.h"

#ifndef ESP_PLATFORM
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#endif

namespace trypillia::esp32 {

// Registers GPIO, PWM, ADC, I2C, UART, SPI, RMT NeoPixel, NVS, DAC, IRQ, Wi-Fi, and system HAL natives on the VM.
void registerEspHal(trypillia_vm_t *vm);

#ifndef ESP_PLATFORM
struct MockHalState {
    std::array<int, 64> gpioModes{};
    std::array<int, 64> gpioLevels{};
    std::array<int, 8> pwmPin{};
    std::array<int, 8> pwmFreq{};
    std::array<int, 8> pwmRes{};
    std::array<int, 8> pwmDuty{};
    std::array<bool, 8> pwmActive{};
    std::array<int, 16> adcValues{};

    bool i2cInitialized = false;
    int i2cSda = -1;
    int i2cScl = -1;
    int i2cFreq = 0;
    std::map<uint16_t, uint8_t> i2cRegs; // key: (addr << 8) | reg
    std::vector<uint8_t> i2cProbeAddrs;
    std::map<uint8_t, std::vector<uint8_t>> i2cLastWritten;
    std::map<uint8_t, std::vector<uint8_t>> i2cReadData;

    std::array<bool, 3> uartActive{};
    std::array<int, 3> uartTxPin{};
    std::array<int, 3> uartRxPin{};
    std::array<int, 3> uartBaud{};
    std::array<std::vector<uint8_t>, 3> uartRxBuf;
    std::array<std::vector<uint8_t>, 3> uartTxBuf;

    bool spiInitialized = false;
    int spiMosi = -1;
    int spiMiso = -1;
    int spiSclk = -1;
    int spiCs = -1;
    int spiFreq = 0;
    std::vector<uint8_t> spiLastTx;
    std::vector<uint8_t> spiNextRx;

    bool neoInitialized = false;
    int neoPin = -1;
    int neoCount = 0;
    int neoShowCount = 0;
    std::vector<uint8_t> neoPixels; // RGB triples (3 * count)

    std::map<std::string, std::string> nvsStrings;
    std::map<std::string, int64_t> nvsInts;

    std::array<int, 2> dacValues{};

    std::array<int, 64> irqEdges{};
    std::vector<int> irqQueue;

    std::string wifiSsid;
    std::string wifiIp;
    int wifiStatus = 0; // 0=disconnected, 1=connecting, 2=connected
    int rebootCount = 0;
    uint64_t lastDeepSleepMs = 0;
};

MockHalState &mockHalState();
void resetMockHal();
void mockPushGpioIrq(int pin);
#endif

} // namespace trypillia::esp32

#endif // TRYPILLIA_ESP32_HAL_H
