set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR xtensa)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

if(DEFINED ESP32_TOOLCHAIN_BIN AND NOT "${ESP32_TOOLCHAIN_BIN}" STREQUAL "")
    set(_esp32_prefix "${ESP32_TOOLCHAIN_BIN}/")
elseif(DEFINED ENV{ESP32_TOOLCHAIN_BIN} AND NOT "$ENV{ESP32_TOOLCHAIN_BIN}" STREQUAL "")
    set(_esp32_prefix "$ENV{ESP32_TOOLCHAIN_BIN}/")
else()
    set(_esp32_prefix "")
endif()

set(CMAKE_C_COMPILER "${_esp32_prefix}xtensa-esp32-elf-gcc")
set(CMAKE_CXX_COMPILER "${_esp32_prefix}xtensa-esp32-elf-g++")
set(CMAKE_AR "${_esp32_prefix}xtensa-esp32-elf-ar")
set(CMAKE_RANLIB "${_esp32_prefix}xtensa-esp32-elf-ranlib")

# Target Xtensa LX6 (ESP32-WROOM-32) with size optimization and longcalls.
set(CMAKE_C_FLAGS_INIT "-mlongcalls -Os -ffunction-sections -fdata-sections -DTRYPILLIA_EMBEDDED=1")
set(CMAKE_CXX_FLAGS_INIT "-mlongcalls -Os -ffunction-sections -fdata-sections -DTRYPILLIA_EMBEDDED=1")

set(TRYPILLIA_EMBEDDED ON CACHE BOOL "Build lightweight embedded VM library" FORCE)

set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
