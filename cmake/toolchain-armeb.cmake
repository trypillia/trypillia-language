set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR armeb)

if(DEFINED ENV{TRYPILLIA_ARMEB_PREFIX} AND NOT "$ENV{TRYPILLIA_ARMEB_PREFIX}" STREQUAL "")
    set(_ARM_PREFIX "$ENV{TRYPILLIA_ARMEB_PREFIX}")
else()
    set(_ARM_PREFIX "armeb-linux-gnueabihf-")
endif()

set(CMAKE_C_COMPILER "${_ARM_PREFIX}gcc")
set(CMAKE_CXX_COMPILER "${_ARM_PREFIX}g++")

set(CMAKE_C_FLAGS_INIT "-mbig-endian -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard")
set(CMAKE_CXX_FLAGS_INIT "-mbig-endian -march=armv7-a -mfpu=vfpv3-d16 -mfloat-abi=hard")

set(CMAKE_CROSSCOMPILING_EMULATOR qemu-armeb)
