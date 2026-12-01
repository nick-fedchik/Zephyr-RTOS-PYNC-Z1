cmake_minimum_required(VERSION 3.13)

set(PICO_SDK_PATH "/home/mfedchyk/.pico-sdk/sdk/2.1.1")
set(PICO_BOARD "waveshare_rp2040_zero")

include(${PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(lab01_uart C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)

pico_sdk_init()

add_executable(lab01_uart
    main.c
)

target_link_libraries(lab01_uart
    pico_stdlib
    hardware_uart
    hardware_gpio
)

pico_enable_stdio_usb(lab01_uart 1)
pico_enable_stdio_uart(lab01_uart 0)

pico_add_extra_outputs(lab01_uart)
