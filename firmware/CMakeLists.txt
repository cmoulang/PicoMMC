# PicoMMC firmware

cmake_minimum_required(VERSION 3.13)

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.3.1)
set(toolchainVersion 15_2_Rel1)
set(picotoolVersion 2.3.1)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
set(PICO_BOARD pico CACHE STRING "Board type")

# Pull in Raspberry Pi Pico SDK (must be before project)
include(pico_sdk_import.cmake)

project(picommc C CXX ASM)

pico_sdk_init()

add_executable(picommc
    main.c
    sniffer.c
    la.c
    regs.c atommc.c sddos.c xfer.c health.c
    responder.c
    sd_card.c
    diskio.c
    storage.c
    settings.c
    lib/fatfs/ff.c
    lib/fatfs/ffunicode.c
    lib/littlefs/lfs.c
    lib/littlefs/lfs_util.c
    )

pico_generate_pio_header(picommc ${CMAKE_CURRENT_LIST_DIR}/bus_sniff.pio)
pico_generate_pio_header(picommc ${CMAKE_CURRENT_LIST_DIR}/la_capture.pio)
pico_generate_pio_header(picommc ${CMAKE_CURRENT_LIST_DIR}/bus_respond.pio)
pico_generate_pio_header(picommc ${CMAKE_CURRENT_LIST_DIR}/sd_spi.pio)

target_include_directories(picommc PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/lib/fatfs
    ${CMAKE_CURRENT_LIST_DIR}/lib/littlefs
    )

target_compile_options(picommc PRIVATE -Wall -Wextra)

# FatFs and littlefs are third-party code: don't hold them to our warning
# flags.
set_source_files_properties(lib/fatfs/ff.c lib/fatfs/ffunicode.c
    lib/littlefs/lfs.c lib/littlefs/lfs_util.c
    PROPERTIES COMPILE_OPTIONS "-Wno-all;-Wno-extra")

# FatFs with exFAT and long filenames needs more than the default 2 KB
# core 0 stack; 4 KB fills its scratch bank. Core 1 keeps 2 KB.
target_compile_definitions(picommc PRIVATE
    PICO_STACK_SIZE=0x1000
    PICO_CORE1_STACK_SIZE=0x800
    LFS_NO_MALLOC       # littlefs: static buffers only (settings.c)
    LFS_NO_DEBUG
    )

target_link_libraries(picommc
    pico_stdlib
    pico_multicore
    hardware_pio
    hardware_dma
    hardware_vreg
    hardware_flash
    hardware_watchdog
    )

# stdio on UART0 (GP0/GP1, 115200 baud) via the debug probe, never USB:
# USB can't be plugged in while the board is on the Atom (no VBUS diode).
pico_enable_stdio_uart(picommc 1)
pico_enable_stdio_usb(picommc 0)

# Run entirely from RAM so the bus-timing code never stalls on flash (XIP).
pico_set_binary_type(picommc copy_to_ram)

pico_add_extra_outputs(picommc)
