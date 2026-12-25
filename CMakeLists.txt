cmake_minimum_required(VERSION 3.24)
project(AIgnition VERSION 0.1.0 LANGUAGES CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(AIGNITION_EXECUTABLE_NAME "${PROJECT_NAME}-v${PROJECT_VERSION}")
configure_file(src/app_version.h.in app_version.h @ONLY)
configure_file(src/app.manifest.in aignition.generated.manifest @ONLY)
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
    configure_file(src/app.ico app.ico COPYONLY)
    execute_process(COMMAND "${CMAKE_CXX_COMPILER}" -dumpspecs
        OUTPUT_VARIABLE gcc_specs COMMAND_ERROR_IS_FATAL ANY)
    string(REGEX MATCH "\\*endfile:\n[^\n]+" gcc_endfile "${gcc_specs}")
    if(gcc_endfile MATCHES "default-manifest\\.o")
        string(REPLACE "%{!shared:%:if-exists(default-manifest.o%s)}" "" gcc_endfile "${gcc_endfile}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/windows-manifest.specs" "${gcc_endfile}\n\n")
    endif()
endif()

add_library(ai_core STATIC
    src/platform.cpp
    src/store_package.cpp
    src/network.cpp
    src/gateway.cpp
    src/installer.cpp
    src/configuration.cpp
)
target_include_directories(ai_core PUBLIC src)
target_include_directories(ai_core PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_definitions(ai_core PUBLIC UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)
target_link_libraries(ai_core PUBLIC comdlg32 ole32 shell32 version advapi32 uuid
    winhttp crypt32 bcrypt wintrust runtimeobject shlwapi xmllite nlohmann_json::nlohmann_json)

add_executable(AIgnition WIN32 src/main.cpp src/windows.rc)
set_target_properties(AIgnition PROPERTIES OUTPUT_NAME "${AIGNITION_EXECUTABLE_NAME}")
target_include_directories(AIgnition PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(AIgnition PRIVATE ai_core comctl32 dwmapi gdiplus)
set_source_files_properties(src/windows.rc PROPERTIES OBJECT_DEPENDS
    "${CMAKE_CURRENT_BINARY_DIR}/app_version.h;${CMAKE_CURRENT_BINARY_DIR}/aignition.generated.manifest;${CMAKE_CURRENT_SOURCE_DIR}/src/app.ico")

if(MSVC)
    target_compile_options(ai_core PRIVATE /utf-8 /W4)
    target_compile_options(AIgnition PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/utf-8;/W4>)
    target_link_options(AIgnition PRIVATE /MANIFEST:NO)
elseif(MINGW)
    target_compile_options(ai_core PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_options(AIgnition PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>)
    target_link_options(AIgnition PRIVATE -municode -static -static-libgcc -static-libstdc++)
    if(DEFINED gcc_endfile AND EXISTS "${CMAKE_CURRENT_BINARY_DIR}/windows-manifest.specs")
        target_link_options(AIgnition PRIVATE "-specs=${CMAKE_CURRENT_BINARY_DIR}/windows-manifest.specs")
    endif()
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(AiAccessTests tests/core.cpp)
    target_link_libraries(AiAccessTests PRIVATE ai_core)
    if(MSVC)
        target_compile_options(AiAccessTests PRIVATE /utf-8 /W4)
    elseif(MINGW)
        target_compile_options(AiAccessTests PRIVATE -Wall -Wextra -Wpedantic)
        target_link_options(AiAccessTests PRIVATE -static -static-libgcc -static-libstdc++)
    endif()
    add_test(NAME native_configuration COMMAND AiAccessTests)
endif()
