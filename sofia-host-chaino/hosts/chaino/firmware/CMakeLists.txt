cmake_minimum_required(VERSION 3.13)

# Pull in Pico SDK (expects PICO_SDK_PATH environment variable or -DPICO_SDK_PATH=...)
include($ENV{PICO_SDK_PATH}/external/pico_sdk_import.cmake)

project(sofia_chaino C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

option(CH_BOARD_HANA "Build Chaino_Hana v1 board profile (RP2040-Zero, GP8 M/S, GP16 NeoPixel, GP29 ADC3)" OFF)
option(CH_BOARD_OLED "Build Chaino_Oled v1 board profile (RP2040-Zero + 1.3in SPI0 SH1106 OLED)" OFF)
option(CH_OLED_SSD1306 "Use SSD1306 power setup and column offset 0 instead of SH1106 offset 2" OFF)

pico_sdk_init()

# Locate sofia-script/2-c relative to sofia-host-chaino/hosts/chaino/firmware
set(SOFIA_2C_DIR "${CMAKE_CURRENT_LIST_DIR}/../../../../sofia-script/2-c" CACHE PATH "Path to sofia-script/2-c")
file(GLOB SOFIA_2C_SRC CONFIGURE_DEPENDS "${SOFIA_2C_DIR}/src/*.c")

add_executable(sofia_chaino
    main.c
    rp_alloc.c
    rp_crc.c
    rp_flash.c
    rp_proto.c
    chaino_dev.c
    chaino_oled_engine.c
    chaino_proto.c
    rp_host.c
    rp_hal_pico.c
    usb_descriptors.c
    ${SOFIA_2C_SRC}
)

target_include_directories(sofia_chaino PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${SOFIA_2C_DIR}/include
)

target_compile_definitions(sofia_chaino PRIVATE
    # SofiaScript MCU build profile
    SF_NO_OS=1
    SF_NO_FILE=1
    SF_NO_JSON=0
    SF_STOPCHECK=1
    SF_GC_FIRST=16384
    SF_MAX_DEPTH=128
    SF_MAX_CCALLS=32
    SF_JSON_DEPTH=32
    SF_USER_H="rp_seed.h"
    # RP2040 Core 0 12 KB stack (in main RAM via memmap_rp2040.ld) + Core 1 3.5 KB stack (SCRATCH_X)
    PICO_STACK_SIZE=0x3000
    PICO_CORE1_STACK_SIZE=0x0E00
    PICO_USE_STACK_GUARDS=1
    PICO_FLASH_SIZE_BYTES=2097152
)

if(CH_BOARD_HANA)
    target_compile_definitions(sofia_chaino PRIVATE CH_BOARD_HANA=1)
elseif(CH_BOARD_OLED)
    target_compile_definitions(sofia_chaino PRIVATE CH_BOARD_OLED=1)
endif()
if(CH_OLED_SSD1306)
    target_compile_definitions(sofia_chaino PRIVATE CH_OLED_SSD1306=1)
endif()

pico_set_linker_script(sofia_chaino ${CMAKE_CURRENT_LIST_DIR}/memmap_rp2040.ld)

target_compile_options(sofia_chaino PRIVATE
    -Wall
    -Wextra
    -Os
)

# Use Pico SDK fast double implementation (Cortex-M0+ No-FPU)
pico_set_double_implementation(sofia_chaino pico)

# CRITICAL: disable SDK USB stdio so printf/panic never corrupts COBS framing
pico_enable_stdio_usb(sofia_chaino 0)
pico_enable_stdio_uart(sofia_chaino 0)

target_link_libraries(sofia_chaino PRIVATE
    pico_stdlib
    pico_multicore
    pico_flash
    pico_rand
    pico_unique_id
    hardware_adc
    hardware_clocks
    hardware_exception
    hardware_flash
    hardware_gpio
    hardware_i2c
    hardware_irq
    hardware_pio
    hardware_pwm
    hardware_spi
    hardware_sync
    hardware_timer
    hardware_uart
    hardware_watchdog
    tinyusb_device
    tinyusb_board
    m
)

if(PICO_BOARD STREQUAL "pico_w")
    target_link_libraries(sofia_chaino PRIVATE pico_cyw43_arch_none)
endif()

pico_add_extra_outputs(sofia_chaino)
