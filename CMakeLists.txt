cmake_minimum_required(VERSION 3.10)
project(trypillia)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(TRYPILLIA_EMBEDDED "Build lightweight embedded VM library (no desktop deps, JIT, or AOT)" OFF)
option(TRYPILLIA_EMBEDDED_NO_COMPILER "Build embedded VM without parser or bytecode compiler (bytecode execution only)" OFF)

if(TRYPILLIA_EMBEDDED)
    set(EMBEDDED_SOURCES
        src/vm/compiler/Value.cpp
        src/vm/core/VM.cpp
        src/vm/core/VMAsync.cpp
        src/vm/core/VMInvocation.cpp
        src/vm/memory/GC.cpp
        src/vm/memory/ObjectRuntime.cpp
        src/vm/serializer/Serializer.cpp
        src/vm/jit/JITCompiler.cpp
        src/native/StdLib.cpp
        src/native/core/Core.cpp
        src/native/crypto/Crypto.cpp
        src/native/fs/FS.cpp
        src/native/json/Json.cpp
        src/native/list/List.cpp
        src/native/map/Map.cpp
        src/native/math/Math.cpp
        src/native/net/Net.cpp
        src/native/net/WebSocket.cpp
        src/native/promise/Promise.cpp
        src/native/random/Random.cpp
        src/native/regex/Regex.cpp
        src/native/string/String.cpp
        src/native/terminal/Terminal.cpp
        src/native/time/Time.cpp
        src/embedded/EmbeddedAPI.cpp
    )

    if(NOT TRYPILLIA_EMBEDDED_NO_COMPILER)
        list(APPEND EMBEDDED_SOURCES
            src/frontend/ast/AST.cpp
            src/frontend/ast/ASTOptimizer.cpp
            src/frontend/lexer/Lexer.cpp
            src/frontend/module/ModuleLoader.cpp
            src/frontend/parser/ParserExpressions.cpp
            src/frontend/parser/ParserStatements.cpp
            src/frontend/semantic/SemanticAnalyzer.cpp
            src/frontend/symbol/SymbolTable.cpp
            src/utils/ErrorHandling.cpp
            src/vm/compiler/BytecodeCompiler.cpp
        )
    endif()

    add_library(trypillia_embedded STATIC ${EMBEDDED_SOURCES})
    target_include_directories(trypillia_embedded PUBLIC include)
    target_compile_definitions(trypillia_embedded PUBLIC TRYPILLIA_EMBEDDED=1)
    if(TRYPILLIA_EMBEDDED_NO_COMPILER)
        target_compile_definitions(trypillia_embedded PUBLIC TRYPILLIA_EMBEDDED_NO_COMPILER=1)
    endif()

    if(NOT CMAKE_CROSSCOMPILING)
        enable_testing()
        find_package(Threads REQUIRED)
        add_executable(trypillia-embedded-test tests/embedded_api_test.cpp)
        target_link_libraries(trypillia-embedded-test PRIVATE trypillia_embedded Threads::Threads)
        add_test(NAME trypillia_embedded_api COMMAND trypillia-embedded-test)

        add_executable(trypillia-esp32-firmware-test
            tests/esp32_firmware_test.cpp
            esp32/firmware/main/FirmwareRuntime.cpp
            esp32/firmware/main/DriveProtocol.cpp
            esp32/firmware/main/EspHal.cpp
        )
        target_include_directories(trypillia-esp32-firmware-test PRIVATE esp32/firmware/main)
        target_link_libraries(trypillia-esp32-firmware-test PRIVATE trypillia_embedded Threads::Threads)
        add_test(NAME trypillia_esp32_firmware COMMAND trypillia-esp32-firmware-test)
    endif()
    return()
endif()

include_directories(include)

# =============================================================
# Source layout
#
# trypillia_core   — common VM, frontend, JIT runtime, serializer.
#                    Built as a STATIC lib so it can be linked into
#                    both the trypillia CLI binary and the
#                    trypillia-test runner. Does NOT include the
#                    AOT encoder, ELF writer, AOT main, or the
#                    Bridge.cpp helpers — those go in trypillia_rt.
#
# trypillia_rt     — minimal runtime for AOT-produced binaries:
#                    jit_*_helper (Bridge.cpp), AOTMain.cpp, the
#                    GC stub used by those helpers. Linked into
#                    the trypillia CLI (so the JIT path still
#                    resolves the symbols) and into AOT binaries
#                    (so they don't need to drag the rest of the
#                    VM in).
#
# trypillia_aot    — AOT-only code: IR, IRLowering, x64 encoder,
#                    object/ELF writer, Linker wrapper. Not linked
#                    into the CLI binary, but the CLI uses it
#                    implicitly when build --aot is invoked (the
#                    CLI binary is built with --whole-archive to
#                    pull in AOTMain's constructor and any other
#                    symbols needed at startup).
# =============================================================

# --- trypillia_core ---

file(GLOB_RECURSE CORE_SOURCES "src/*.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/test_runner_main.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/embedded/EmbeddedAPI.cpp")
# Bridge.cpp moves to trypillia_rt (so AOT binaries don't need the
# rest of the VM).
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/jit/Bridge.cpp")
# AOT sources move to trypillia_aot.
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/AOTMain.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/AOTRuntime.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/AOTModule.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/Linker.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/arm32/Encoder.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/arm32/Arm32ObjectBackend.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/arm64/Encoder.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/arm64/Arm64ObjectBackend.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/x64/Encoder.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/x64/X64ObjectBackend.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/object/CoffWriter.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/object/ElfWriter.cpp")
list(REMOVE_ITEM CORE_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/vm/aot/object/MachOWriter.cpp")

include(FetchContent)
FetchContent_Declare(
  mbedtls
  GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
  GIT_TAG        v3.6.0
)
set(ENABLE_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ENABLE_TESTING OFF CACHE BOOL "" FORCE)
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "" FORCE)
set(ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(mbedtls)

FetchContent_Declare(
  sljit
  GIT_REPOSITORY https://github.com/zherczeg/sljit.git
  # Pinned: building against a moving `master` made builds non-reproducible.
  GIT_TAG        23d64b71b8f5fa51d774a01459770f7e1b68d371
)
FetchContent_GetProperties(sljit)
if(NOT sljit_POPULATED)
  FetchContent_Populate(sljit)
endif()

include_directories(include ${sljit_SOURCE_DIR}/sljit_src)

add_library(trypillia_core STATIC ${CORE_SOURCES} ${sljit_SOURCE_DIR}/sljit_src/sljitLir.c)
target_include_directories(trypillia_core PUBLIC include ${sljit_SOURCE_DIR}/sljit_src)
target_link_libraries(trypillia_core PUBLIC mbedtls mbedx509 mbedcrypto)

include(CheckCSourceCompiles)
check_c_source_compiles("
#if !(defined(__arm__) && !defined(__ARM_PCS_VFP) && !defined(__SOFTFP__))
#error not_gcc_arm32_softfp
#endif
int main(void) { return 0; }
" TRYPILLIA_ARM32_NEEDS_SOFTFP_DEF)
if(TRYPILLIA_ARM32_NEEDS_SOFTFP_DEF)
    target_compile_definitions(trypillia_core PRIVATE __SOFTFP__=1)
endif()

check_c_source_compiles("
#if defined(__arm__) && !(defined(__ARM_FP) && ((__ARM_FP & 8) != 0))
#error no_fpu
#endif
int main(void) { return 0; }
" TRYPILLIA_HAS_JIT_FPU)

option(TRYPILLIA_ENABLE_FFI "Enable native FFI module (requires libffi)" ON)

if(TRYPILLIA_ENABLE_FFI)
    find_package(unofficial-libffi CONFIG QUIET)
    if(unofficial-libffi_FOUND)
        target_link_libraries(trypillia_core PUBLIC unofficial::libffi::libffi)
    elseif(APPLE)
        find_library(FFI_LIBRARIES ffi REQUIRED)
        target_link_libraries(trypillia_core PUBLIC ${FFI_LIBRARIES})
    else()
        find_package(PkgConfig REQUIRED)
        pkg_check_modules(FFI REQUIRED libffi)
        target_link_libraries(trypillia_core PUBLIC ${FFI_LIBRARIES})
        target_include_directories(trypillia_core PUBLIC ${FFI_INCLUDE_DIRS})
    endif()
    # dlopen/dlsym/dlclose for the FFI module (native/ffi/FFI.cpp). CMAKE_DL_LIBS
    # is empty on platforms where these are already part of libc (e.g. modern
    # glibc) and "-ldl" on platforms where a separate library is still required.
    target_link_libraries(trypillia_core PUBLIC ${CMAKE_DL_LIBS})
    target_compile_definitions(trypillia_core PUBLIC TRYPILLIA_ENABLE_FFI=1)
endif()

# --- trypillia_rt (Bridge.cpp + AOTMain.cpp) ---

add_library(trypillia_rt STATIC
    src/vm/jit/Bridge.cpp
    src/vm/aot/AOTMain.cpp
    src/vm/aot/AOTRuntime.cpp
)
target_include_directories(trypillia_rt PUBLIC include)

# The runtime depends on the core VM (for `VM` in AOTMain and the
# helpers). We link PUBLIC so that anything linking trypillia_rt
# also gets the transitive dependency chain.
target_link_libraries(trypillia_rt PUBLIC trypillia_core)

# --- trypillia_aot (AOT-only code) ---

add_library(trypillia_aot STATIC
    src/vm/aot/AOTModule.cpp
    src/vm/aot/Linker.cpp
    src/vm/aot/arm32/Encoder.cpp
    src/vm/aot/arm32/Arm32ObjectBackend.cpp
    src/vm/aot/arm64/Encoder.cpp
    src/vm/aot/arm64/Arm64ObjectBackend.cpp
    src/vm/aot/x64/Encoder.cpp
    src/vm/aot/x64/X64ObjectBackend.cpp
    src/vm/aot/object/CoffWriter.cpp
    src/vm/aot/object/ElfWriter.cpp
    src/vm/aot/object/MachOWriter.cpp
)
target_include_directories(trypillia_aot PUBLIC include)
target_link_libraries(trypillia_aot PUBLIC trypillia_rt trypillia_core)

# --- CLI binaries ---

# The AOTMain/AOTModule/Linker symbols must be present in the final binary even
# though nothing references them directly, so trypillia_aot is linked as a whole
# archive. The flag spelling is linker specific, so pick it per platform
# (GNU-style `-Wl,--whole-archive` is not understood by Apple's ld or MSVC).
function(trypillia_link_whole_aot target)
    if(MSVC)
        target_link_libraries(${target} PRIVATE trypillia_aot trypillia_core trypillia_rt)
        target_link_options(${target} PRIVATE "/WHOLEARCHIVE:$<TARGET_FILE:trypillia_aot>")
    elseif(APPLE)
        target_link_libraries(${target} PRIVATE
            "-Wl,-force_load,$<TARGET_FILE:trypillia_aot>" trypillia_aot trypillia_core trypillia_rt)
    else()
        target_link_libraries(${target} PRIVATE
            -Wl,--whole-archive trypillia_aot -Wl,--no-whole-archive
            trypillia_core
            trypillia_rt)
    endif()
endfunction()

add_executable(trypillia src/main.cpp)
trypillia_link_whole_aot(trypillia)

add_executable(trypillia-test src/test_runner_main.cpp)
trypillia_link_whole_aot(trypillia-test)

# Checks the diagnostics the semantic analysis reports against `// expect:` annotations in
# diagnostics_tests/*.try.
add_executable(trypillia-diagnostics-test tests/diagnostics_test.cpp)
trypillia_link_whole_aot(trypillia-diagnostics-test)

# Every global the VM defines must be known to the semantic analyzer.
add_executable(trypillia-stdlib-symbols-test tests/stdlib_symbols_test.cpp)
trypillia_link_whole_aot(trypillia-stdlib-symbols-test)

# AOT differential tests: every program in aot_tests is run through the
# interpreter and through `build --aot`; stdout and exit code must match.
# AOT output is x86-64 ELF, so these only run on x86-64 Linux.
enable_testing()
if((CMAKE_SYSTEM_NAME STREQUAL "Linux" OR CMAKE_SYSTEM_NAME STREQUAL "Darwin") AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64|aarch64|arm64|ARM64|arm|armv7l|armv7")
    add_test(NAME trypillia_unit COMMAND trypillia-test tests
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME trypillia_diagnostics COMMAND trypillia-diagnostics-test diagnostics_tests
             WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME trypillia_stdlib_symbols COMMAND trypillia-stdlib-symbols-test)

    # Running a program that the analysis found errors in is refused, unless --no-check is
    # given; --global=NAME declares a name the host provides.
    add_test(NAME trypillia_run_refuses_errors
             COMMAND trypillia ${CMAKE_CURRENT_SOURCE_DIR}/aot_tests/undefined_var.try)
    set_tests_properties(trypillia_run_refuses_errors PROPERTIES
        WILL_FAIL TRUE FAIL_REGULAR_EXPRESSION "Panic:")
    add_test(NAME trypillia_run_no_check
             COMMAND trypillia --no-check ${CMAKE_CURRENT_SOURCE_DIR}/aot_tests/undefined_var.try)
    set_tests_properties(trypillia_run_no_check PROPERTIES
        PASS_REGULAR_EXPRESSION "Panic: Undefined variable")
    add_test(NAME trypillia_check_without_global
             COMMAND trypillia check ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics_tests/host_global.try)
    set_tests_properties(trypillia_check_without_global PROPERTIES WILL_FAIL TRUE)
    add_test(NAME trypillia_check_with_global
             COMMAND trypillia check --global=hostThing
                     ${CMAKE_CURRENT_SOURCE_DIR}/diagnostics_tests/host_global.try)
    # The CLI only prints analyzer errors and keeps going, so check the output explicitly:
    # mutual recursion between top-level functions must analyse cleanly.
    add_test(NAME trypillia_fn_recursion_analysis
             COMMAND trypillia ${CMAKE_CURRENT_SOURCE_DIR}/aot_tests/fn_recursion.try)
    set_tests_properties(trypillia_fn_recursion_analysis PROPERTIES
        FAIL_REGULAR_EXPRESSION "Error:;Panic:")
    if(TRYPILLIA_HAS_JIT_FPU)
        add_test(NAME trypillia_jit_returned_closure
            COMMAND trypillia ${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/jit_closure.try)
        set_tests_properties(trypillia_jit_returned_closure PROPERTIES
            ENVIRONMENT "TRYPILLIA_TRACE_JIT=1"
            PASS_REGULAR_EXPRESSION "JIT compiled makeAdder at call"
            FAIL_REGULAR_EXPRESSION "closure mismatch;JIT ABORTED;Error:;Panic:")
    endif()
    add_test(NAME trypillia_aot_differential
        COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/aot_tests/run_aot_tests.sh
                $<TARGET_FILE:trypillia> $<TARGET_FILE:trypillia_rt>)
    # Bare-metal (--freestanding) tests: reject tests always run; the QEMU boot tests
    # are skipped by the script when nasm/ld/objcopy/qemu-system-x86_64 are missing.
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64" AND NOT CMAKE_CROSSCOMPILING)
        add_test(NAME trypillia_baremetal
            COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/baremetal_tests/run_baremetal_tests.sh $<TARGET_FILE:trypillia>)
    endif()
    if(CMAKE_CROSSCOMPILING AND CMAKE_CROSSCOMPILING_EMULATOR)
        string(REPLACE ";" " " TRYPILLIA_EMU_STR "${CMAKE_CROSSCOMPILING_EMULATOR}")
        set_tests_properties(trypillia_aot_differential PROPERTIES
            ENVIRONMENT "TRYPILLIA_EMU=${TRYPILLIA_EMU_STR};TRYPILLIA_AOT_CXX=${CMAKE_CXX_COMPILER}")
    endif()
endif()

# Explicitly link atomic for 32-bit ARM (like Android/Termux armv7)
include(CheckLibraryExists)
check_library_exists(atomic __atomic_fetch_add_4 "" HAVE_LIBATOMIC)
if(HAVE_LIBATOMIC OR ANDROID OR CMAKE_SYSTEM_NAME MATCHES "Android|Linux")
    target_link_libraries(trypillia_core PUBLIC atomic)
endif()

# Explicitly link filesystem for older compilers (Clang 9 in Termux)
find_library(CXXFS_LIB NAMES c++fs stdc++fs c++experimental)
if(CXXFS_LIB)
    target_link_libraries(trypillia_core PUBLIC ${CXXFS_LIB})
endif()

if(DEFINED ARTIFACT_NAME)
    set_target_properties(trypillia PROPERTIES OUTPUT_NAME "${ARTIFACT_NAME}")
endif()

if(MSVC)
    target_compile_options(trypillia PRIVATE /wd4244 /wd4267)
    target_compile_definitions(trypillia PRIVATE _CRT_SECURE_NO_WARNINGS)
    target_compile_options(trypillia_core PRIVATE /wd4244 /wd4267)
    target_compile_definitions(trypillia_core PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
