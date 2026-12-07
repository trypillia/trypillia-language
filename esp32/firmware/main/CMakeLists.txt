idf_component_register(
    SRCS
        "main.cpp"
        "FirmwareRuntime.cpp"
        "DriveProtocol.cpp"
        "EspHal.cpp"
    INCLUDE_DIRS "."
    REQUIRES esp32 driver spiffs nvs_flash esp_wifi esp_netif esp_event esp_adc esp_timer
)
