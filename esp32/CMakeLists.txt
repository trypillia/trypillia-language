set(TRYPILLIA_ESP_SRCS
    "../src/vm/compiler/Value.cpp"
    "../src/vm/core/VM.cpp"
    "../src/vm/core/VMAsync.cpp"
    "../src/vm/core/VMInvocation.cpp"
    "../src/vm/memory/GC.cpp"
    "../src/vm/memory/ObjectRuntime.cpp"
    "../src/vm/serializer/Serializer.cpp"
    "../src/vm/jit/JITCompiler.cpp"
    "../src/native/StdLib.cpp"
    "../src/native/core/Core.cpp"
    "../src/native/crypto/Crypto.cpp"
    "../src/native/fs/FS.cpp"
    "../src/native/json/Json.cpp"
    "../src/native/list/List.cpp"
    "../src/native/map/Map.cpp"
    "../src/native/math/Math.cpp"
    "../src/native/net/Net.cpp"
    "../src/native/net/WebSocket.cpp"
    "../src/native/promise/Promise.cpp"
    "../src/native/random/Random.cpp"
    "../src/native/regex/Regex.cpp"
    "../src/native/string/String.cpp"
    "../src/native/terminal/Terminal.cpp"
    "../src/native/time/Time.cpp"
    "../src/embedded/EmbeddedAPI.cpp"
)

if(NOT CONFIG_TRYPILLIA_NO_COMPILER AND NOT TRYPILLIA_EMBEDDED_NO_COMPILER)
    list(APPEND TRYPILLIA_ESP_SRCS
        "../src/frontend/ast/AST.cpp"
        "../src/frontend/ast/ASTOptimizer.cpp"
        "../src/frontend/lexer/Lexer.cpp"
        "../src/frontend/module/ModuleLoader.cpp"
        "../src/frontend/parser/ParserExpressions.cpp"
        "../src/frontend/parser/ParserStatements.cpp"
        "../src/frontend/semantic/SemanticAnalyzer.cpp"
        "../src/frontend/symbol/SymbolTable.cpp"
        "../src/utils/ErrorHandling.cpp"
        "../src/vm/compiler/BytecodeCompiler.cpp"
    )
endif()

idf_component_register(
    SRCS ${TRYPILLIA_ESP_SRCS}
    INCLUDE_DIRS "../include"
    REQUIRES freertos esp_hw_support lwip esp_http_client mbedtls
)

target_compile_definitions(${COMPONENT_LIB} PUBLIC TRYPILLIA_EMBEDDED=1)
if(CONFIG_TRYPILLIA_NO_COMPILER OR TRYPILLIA_EMBEDDED_NO_COMPILER)
    target_compile_definitions(${COMPONENT_LIB} PUBLIC TRYPILLIA_EMBEDDED_NO_COMPILER=1)
endif()
target_compile_options(${COMPONENT_LIB} PRIVATE -std=gnu++20 -fexceptions -frtti)
