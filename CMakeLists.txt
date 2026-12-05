# ====================================================================================
# Nutrino pico firmware
# Uses lib/pico_captive_connect and lib/pico_common_sensors_lib (git submodules, v0.2.0)
# ====================================================================================

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Use an installed Pico SDK if PICO_SDK_PATH is set; otherwise download it.
if (NOT DEFINED PICO_SDK_PATH AND NOT DEFINED ENV{PICO_SDK_PATH})
    set(PICO_SDK_FETCH_FROM_GIT ON)
endif()
set(PICOTOOL_FETCH_FROM_GIT_PATH "${CMAKE_SOURCE_DIR}/.pico-deps" CACHE PATH "Shared picotool path")

set(PICO_BOARD pico2_w CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(nutrino C CXX ASM)

# Initialise the Raspberry Pi Pico SDK
pico_sdk_init()

# Libraries (each brings its own dependencies)
add_subdirectory(lib/pico_captive_connect)
add_subdirectory(lib/pico_common_sensors_lib)

# ------------------------------------------------------------------------------------
# Firmware
# ------------------------------------------------------------------------------------
add_executable(${PROJECT_NAME}
    src/main.cpp
)

pico_set_program_name(${PROJECT_NAME} "nutrino")
pico_set_program_version(${PROJECT_NAME} "0.2.0")

# stdio over USB, not UART
pico_enable_stdio_uart(${PROJECT_NAME} 0)
pico_enable_stdio_usb(${PROJECT_NAME} 1)

target_compile_options(${PROJECT_NAME} PRIVATE -Wall -Wextra)

target_link_libraries(${PROJECT_NAME}
    pico_stdlib
    hardware_uart
    pico_captive_connect
    pico_common_sensors_lib
)

pico_add_extra_outputs(${PROJECT_NAME})
