cmake_minimum_required(VERSION 3.13)

# Default to the Pico 2 W / WH (RP2350); override with -DPICO_BOARD=...
set(PICO_BOARD pico2_w CACHE STRING "Board type")

include(pico_sdk_import.cmake)          # must come before project()
project(picovm C CXX ASM)
set(CMAKE_C_STANDARD 11)

pico_sdk_init()

set(PAGE_SIZE 4096 CACHE STRING "VM page size in bytes (multiple of 512)")
set(V_MEM 16777216 CACHE STRING "Virtual memory size in bytes (multiple of PAGE_SIZE)")
set(P_MEM 262144 CACHE STRING "RAM for page frames in bytes (multiple of PAGE_SIZE)")

# VM library
file(GLOB PICOVM_SRCS CONFIGURE_DEPENDS src/*.c src/*.cpp)
add_library(picovm STATIC ${PICOVM_SRCS} src/arch/armv8m/fault_entry.S)
target_include_directories(picovm PUBLIC include)
target_compile_definitions(picovm PUBLIC PAGE_SIZE=${PAGE_SIZE} V_MEM=${V_MEM} P_MEM=${P_MEM})
target_compile_options(picovm PRIVATE -Wall -Wextra)

# SD card over SPI (Pico-only drivers)
add_library(sd STATIC drivers/spi_dev.c drivers/sd.c)
target_include_directories(sd PUBLIC drivers)
target_link_libraries(sd PUBLIC pico_stdlib hardware_spi)
target_compile_options(sd PRIVATE -Wall -Wextra)

# FatFs (ChaN, third_party/fatfs) on the SD card; config in drivers/ffconf.h
add_library(fatfs STATIC third_party/fatfs/ff.c third_party/fatfs/ffunicode.c
            third_party/fatfs/ffsystem.c drivers/sd_diskio.c drivers/fs_posix.c)
target_include_directories(fatfs PUBLIC third_party/fatfs drivers)
target_link_libraries(fatfs PUBLIC sd pico_stdio)
target_compile_options(fatfs PRIVATE $<$<COMPILE_LANGUAGE:C>:-Wall>)

# The VM library uses the SD driver (and through it the Pico SDK)
target_link_libraries(picovm PUBLIC sd fatfs hardware_exception hardware_sync)

# C++ new/delete come from src/vm_new.cpp, not the SDK
target_compile_definitions(picovm PUBLIC PICO_CXX_DISABLE_ALLOCATION_OVERRIDES=1)

# picovm_redirect_malloc(file.c ...): make malloc/calloc/realloc/free in these
# C files use the VM heap, without changing their source. Leaves every other
# file (including the SDK's) on the normal heap.
set(PICOVM_REDIRECT_HEADER ${CMAKE_CURRENT_SOURCE_DIR}/include/vm_malloc_redirect.h)
function(picovm_redirect_malloc)
    foreach(src ${ARGN})
        if (src MATCHES "\\.c$")
            set_property(SOURCE ${src} APPEND PROPERTY COMPILE_OPTIONS
                         -include ${PICOVM_REDIRECT_HEADER})
        endif()
    endforeach()
endfunction()

# Firmware images: printf over USB serial, .uf2/.bin/.hex outputs
function(picovm_firmware name)
    pico_enable_stdio_usb(${name} 1)
    pico_enable_stdio_uart(${name} 0)
    pico_add_extra_outputs(${name})
endfunction()

add_executable(picovm_fw main.c)
target_link_libraries(picovm_fw picovm pico_stdlib)
picovm_firmware(picovm_fw)

add_executable(vector_test examples/vector_test.cpp)
target_link_libraries(vector_test picovm pico_stdlib hardware_watchdog hardware_exception)
picovm_firmware(vector_test)

add_executable(gb_test examples/gb_test.cpp)
target_link_libraries(gb_test picovm pico_stdlib hardware_watchdog hardware_exception)
picovm_firmware(gb_test)

add_executable(fs_test examples/fs_test.c)
target_link_libraries(fs_test fatfs pico_stdlib)
picovm_firmware(fs_test)

add_executable(vm_fs_test examples/vm_fs_test.cpp)
target_link_libraries(vm_fs_test picovm pico_stdlib hardware_watchdog hardware_exception)
picovm_firmware(vm_fs_test)

add_executable(fp_test examples/fp_test.cpp)
target_link_libraries(fp_test picovm pico_stdlib hardware_watchdog hardware_exception)
picovm_firmware(fp_test)

add_executable(stdio_test examples/stdio_test.c)
target_link_libraries(stdio_test picovm pico_stdlib)
picovm_redirect_malloc(examples/stdio_test.c)
picovm_firmware(stdio_test)

add_executable(mmap_test examples/mmap_test.c)
target_link_libraries(mmap_test picovm pico_stdlib)
picovm_firmware(mmap_test)

add_executable(sd_test examples/sd_test.c)
target_link_libraries(sd_test sd pico_stdlib)
picovm_firmware(sd_test)
