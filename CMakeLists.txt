cmake_minimum_required(VERSION 3.24)
project(AiAccessAssistant VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
include(FetchContent)
set(JSON_BuildTests OFF CACHE INTERNAL "")
FetchContent_Declare(json
    URL "${CMAKE_CURRENT_SOURCE_DIR}/vendor/nlohmann-json-3.12.0.tar.xz"
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(json)
if(MINGW)
    string(APPEND CMAKE_RC_FLAGS " --use-temp-file")
    configure_file(src/app.manifest app.manifest COPYONLY)
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpspecs
        OUTPUT_VARIABLE gcc_specs COMMAND_ERROR_IS_FATAL ANY)
    string(REGEX MATCH "\\*endfile:\n[^\n]+" gcc_endfile "${gcc_specs}")
    if(gcc_endfile MATCHES "default-manifest\\.o")
        string(REPLACE "%{!shared:%:if-exists(default-manifest.o%s)}" "" gcc_endfile "${gcc_endfile}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/windows-manifest.specs" "${gcc_endfile}\n\n")
    endif()
endif()

add_executable(AiAccessAssistant WIN32
    src/main.cpp
    src/platform.cpp
    src/network.cpp
    src/gateway.cpp
    src/installer.cpp
    src/configuration.cpp
    src/windows.rc
)
set_source_files_properties(src/windows.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/app.manifest")
target_compile_definitions(AiAccessAssistant PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(AiAccessAssistant PRIVATE comctl32 comdlg32 ole32 shell32 version advapi32 uuid
    winhttp crypt32 bcrypt wintrust nlohmann_json::nlohmann_json)

if(MSVC)
    target_compile_options(AiAccessAssistant PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4>)
    target_link_options(AiAccessAssistant PRIVATE /MANIFEST:NO)
elseif(MINGW)
    target_compile_options(AiAccessAssistant PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>)
    target_link_options(AiAccessAssistant PRIVATE -municode -static -static-libgcc -static-libstdc++)
    if(DEFINED gcc_endfile AND EXISTS "${CMAKE_CURRENT_BINARY_DIR}/windows-manifest.specs")
        target_link_options(AiAccessAssistant PRIVATE "-specs=${CMAKE_CURRENT_BINARY_DIR}/windows-manifest.specs")
    endif()
endif()
