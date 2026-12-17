PAGE_SIZE ?= 4096# VM page size in bytes (multiple of 512); see docs/performance.md

V_MEM ?= 16777216

P_MEM ?= 262144# RAM for page frames (P_MEM / PAGE_SIZE frames)

PICO_BUILD := build/pico# CMake (Pico SDK) build directory

# Configure CMake on every lib/firmware build so the values above always reach
# the Pico build (unchanged values recompile nothing)
CMAKE_CONFIGURE := cmake -S . -B $(PICO_BUILD) -DPAGE_SIZE=$(PAGE_SIZE) -DV_MEM=$(V_MEM) -DP_MEM=$(P_MEM)

SRCS := $(wildcard src/*.c)

# Flags shared by both builds
COMMON_CFLAGS := -O2 -Wall -Wextra -Iinclude -DPAGE_SIZE=$(PAGE_SIZE) -DV_MEM=$(V_MEM) -DP_MEM=$(P_MEM)

# ---- ARM (target) build ----
ARM_CROSS   ?= arm-none-eabi-
ARM_CC      := $(ARM_CROSS)gcc
ARM_AR      := $(ARM_CROSS)ar
ARM_CPU     ?= cortex-m33# the arch/armv8m assembly needs ARMv8-M Mainline
ARM_ARCH    := -mcpu=$(ARM_CPU) -mthumb
ARM_CFLAGS  ?=
ARM_LDFLAGS ?= --specs=nosys.specs
ARM_OBJS    := $(patsubst src/%.c,build/arm/%.o,$(SRCS))

# Arch-specific assembly (target only, not part of the host build)
ARM_ASM_DIR  := src/arch/armv8m
ARM_ASM_SRCS := $(wildcard $(ARM_ASM_DIR)/*.S)
ARM_ASM_OBJS := $(patsubst $(ARM_ASM_DIR)/%.S,build/arm/arch/%.o,$(ARM_ASM_SRCS))

# ---- Host (laptop) build ----
HOST_CC      ?= gcc
HOST_AR      ?= ar
HOST_CFLAGS  ?= -g
HOST_LDFLAGS ?=
HOST_OBJS    := $(patsubst src/%.c,build/host/%.o,$(SRCS))

all: lib

# ---- ARM rules ----
# Built by CMake: the library uses the SD driver, which needs the Pico SDK
lib:
	$(CMAKE_CONFIGURE)
	cmake --build $(PICO_BUILD) --target picovm -j

build/arm/picovm.a: $(ARM_OBJS) $(ARM_ASM_OBJS)
	$(ARM_AR) rcs $@ $^

build/arm/%.o: src/%.c | build/arm
	$(ARM_CC) $(ARM_ARCH) $(COMMON_CFLAGS) $(ARM_CFLAGS) -c $< -o $@

build/arm/arch/%.o: $(ARM_ASM_DIR)/%.S | build/arm/arch
	$(ARM_CC) $(ARM_ARCH) $(COMMON_CFLAGS) $(ARM_CFLAGS) -c $< -o $@

# ---- Host rules ----
test: exe/main
	./exe/main

exe/main: build/host/main.o build/host/picovm.a | exe
	$(HOST_CC) $(HOST_LDFLAGS) $^ -o $@

build/host/picovm.a: $(HOST_OBJS)
	$(HOST_AR) rcs $@ $^

build/host/main.o: main.c | build/host
	$(HOST_CC) $(COMMON_CFLAGS) $(HOST_CFLAGS) -c $< -o $@

build/host/%.o: src/%.c | build/host
	$(HOST_CC) $(COMMON_CFLAGS) $(HOST_CFLAGS) -c $< -o $@

# ---- Pico 2 firmware (CMake + Pico SDK) ----
FW         ?= picovm_fw# which firmware `make flash` loads, e.g. FW=sd_test
PICO_UF2   := $(PICO_BUILD)/$(FW).uf2

# Builds only the image `make flash` loads (FW=...), so one broken
# firmware doesn't block the others
firmware:
	$(CMAKE_CONFIGURE)
	cmake --build $(PICO_BUILD) --target $(FW) -j

# Give the Pico back to Windows if `make monitor` attached it to WSL
flash: firmware
	@busid=$$(usbipd.exe list 2>/dev/null | tr -d '\r' | grep -i ' 2e8a:' | grep Attached | cut -d' ' -f1); \
	if [ -n "$$busid" ]; then echo "Detaching Pico ($$busid) from WSL"; usbipd.exe detach --busid $$busid; sleep 2; fi
	powershell.exe -NoProfile -ExecutionPolicy Bypass -File "$$(wslpath -w scripts/flash.ps1)" -Uf2 "$$(wslpath -w $(PICO_UF2))"

# Copy files to the SD card's root over USB (no card reader needed):
#   make upload FILES="model.bin tok.bin"
upload:
	@test -n "$(FILES)" || { echo 'usage: make upload FILES="file ..."'; exit 1; }
	$(MAKE) flash FW=upload
	@dev=$$(bash scripts/attach.sh) && python3 scripts/upload.py $$dev put $(FILES) && python3 scripts/upload.py $$dev ls

# Serial console via picocom (BAUD=... to override; exit with Ctrl-A Ctrl-X)
monitor:
	@bash scripts/monitor.sh

# ---- Directories ----
build/arm build/arm/arch build/host exe:
	mkdir -p $@

# Removes build outputs; keeps CMake's configuration in $(PICO_BUILD)
clean:
	rm -rf build/arm build/host exe/*
	if [ -f $(PICO_BUILD)/CMakeCache.txt ]; then cmake --build $(PICO_BUILD) --target clean; fi

# Also removes the CMake build directory (next build reconfigures from scratch)
distclean: clean
	rm -rf $(PICO_BUILD)

.PHONY: all lib test clean distclean firmware flash monitor upload
