cmake_minimum_required(VERSION 3.20)
project(CordsFMRadio LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(CORDSFM_USE_VICEHOOK "Enable optional ViceHook/SDK in-car hook adapter" OFF)

include(FetchContent)
FetchContent_Declare(
    miniaudio
    GIT_REPOSITORY https://github.com/mackron/miniaudio.git
    GIT_TAG        0.11.21
    GIT_SHALLOW    TRUE
)
FetchContent_GetProperties(miniaudio)
if(NOT miniaudio_POPULATED)
    FetchContent_Populate(miniaudio)
endif()

add_library(CordsFMRadio SHARED
    src/dllmain.cpp
    src/logger.cpp
    src/config.cpp
    src/playlist.cpp
    src/stream_resolver.cpp
    src/audio_engine.cpp
    src/radio_controller.cpp
    src/game_hook.cpp
    src/distance_tracker.cpp
)

target_include_directories(CordsFMRadio PRIVATE
    src
    "${CMAKE_SOURCE_DIR}/third_party/vise_sdk"
    "${miniaudio_SOURCE_DIR}"
)

target_compile_definitions(CordsFMRadio PRIVATE
    MA_NO_ENCODING
    MA_NO_GENERATION
)

if(CORDSFM_USE_VICEHOOK)
    target_compile_definitions(CordsFMRadio PRIVATE CORDSFM_USE_VICEHOOK=1)
endif()

if(WIN32)
    target_compile_definitions(CordsFMRadio PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(CordsFMRadio PRIVATE
        mfplat
        mfreadwrite
        mfuuid
        ole32
        winhttp
        user32
    )
endif()

# VODKA loads both .dll and .asi directly from its mods/ folder.
set_target_properties(CordsFMRadio PROPERTIES
    PREFIX ""
    OUTPUT_NAME "CordsFMRadio"
    SUFFIX ".asi"
)

add_custom_command(TARGET CordsFMRadio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/config/CordsFMRadio.ini"
        "$<TARGET_FILE_DIR:CordsFMRadio>/CordsFMRadio.ini"
    COMMAND ${CMAKE_COMMAND} -E make_directory
        "$<TARGET_FILE_DIR:CordsFMRadio>/CordsFMRadio/music"
)
