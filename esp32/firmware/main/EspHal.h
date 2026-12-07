#ifndef TRYPILLIA_ESP32_HAL_H
#define TRYPILLIA_ESP32_HAL_H

#include "trypillia_embedded.h"

#ifndef ESP_PLATFORM
#include <array>
#include <cstdint>
#include <map>
#include <string>
#endif

namespace trypillia::esp32 {

// Registers GPIO, PWM, ADC, I2C, Wi-Fi, and system HAL natives on the VM.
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
    std::string wifiSsid;
    std::string wifiIp;
    int wifiStatus = 0; // 0=disconnected, 1=connecting, 2=connected
    int rebootCount = 0;
    uint64_t lastDeepSleepMs = 0;
};

MockHalState &mockHalState();
void resetMockHal();
#endif

} // namespace trypillia::esp32

#endif // TRYPILLIA_ESP32_HAL_H
