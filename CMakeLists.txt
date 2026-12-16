cmake_minimum_required(VERSION 3.13)

# Default to the Pico 2 W / WH (RP2350); override with -DPICO_BOARD=...
set(PICO_BOARD pico2_w CACHE STRING "Board type")

include(pico_sdk_import.cmake)          # must come before project()
project(picovm C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

set(PAGE_SIZE 4096 CACHE STRING "VM page size in bytes (multiple of 512)")
set(V_MEM 16777216 CACHE STRING "Virtual memory size in bytes (multiple of PAGE_SIZE)")

# VM library
file(GLOB PICOVM_SRCS CONFIGURE_DEPENDS src/*.c)
add_library(picovm STATIC ${PICOVM_SRCS})
target_include_directories(picovm PUBLIC include)
target_compile_definitions(picovm PUBLIC PAGE_SIZE=${PAGE_SIZE} V_MEM=${V_MEM})
target_compile_options(picovm PRIVATE -Wall -Wextra)

# SD card over SPI (Pico-only drivers)
add_library(sd STATIC drivers/spi_dev.c drivers/sd.c)
target_include_directories(sd PUBLIC drivers)
target_link_libraries(sd PUBLIC pico_stdlib hardware_spi)
target_compile_options(sd PRIVATE -Wall -Wextra)

# The VM library uses the SD driver (and through it the Pico SDK)
target_link_libraries(picovm PUBLIC sd)

# Firmware images: printf over USB serial, .uf2/.bin/.hex outputs
function(picovm_firmware name)
    pico_enable_stdio_usb(${name} 1)
    pico_enable_stdio_uart(${name} 0)
    pico_add_extra_outputs(${name})
endfunction()

add_executable(picovm_fw main.c)
# Compiled into the executable, not the library: the SDK's weak isr_memmanage
# would stop the linker pulling ours out of a static archive
target_sources(picovm_fw PRIVATE src/arch/armv8m/fault_entry.S)
target_link_libraries(picovm_fw picovm pico_stdlib)
picovm_firmware(picovm_fw)

add_executable(sd_test examples/sd_test.c)
target_link_libraries(sd_test sd pico_stdlib)
picovm_firmware(sd_test)
