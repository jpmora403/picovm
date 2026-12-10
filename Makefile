PAGE_SIZE ?= 4096

SRCS := $(wildcard src/*.c)

# Flags shared by both builds
COMMON_CFLAGS := -O2 -Wall -Wextra -Iinclude -DPAGE_SIZE=$(PAGE_SIZE)

# ---- ARM (target) build ----
ARM_CROSS   ?= arm-none-eabi-
ARM_CC      := $(ARM_CROSS)gcc
ARM_AR      := $(ARM_CROSS)ar
ARM_CFLAGS  ?=
ARM_LDFLAGS ?= --specs=nosys.specs
ARM_OBJS    := $(patsubst src/%.c,build/arm/%.o,$(SRCS))

# ---- Host (laptop) build ----
HOST_CC      ?= gcc
HOST_AR      ?= ar
HOST_CFLAGS  ?= -g
HOST_LDFLAGS ?=
HOST_OBJS    := $(patsubst src/%.c,build/host/%.o,$(SRCS))

all: lib

# ---- ARM rules ----
lib: build/arm/picovm.a

build/arm/picovm.a: $(ARM_OBJS)
	$(ARM_AR) rcs $@ $^

build/arm/%.o: src/%.c | build/arm
	$(ARM_CC) $(COMMON_CFLAGS) $(ARM_CFLAGS) -c $< -o $@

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

# ---- Directories ----
build/arm build/host exe:
	mkdir -p $@

clean:
	rm -rf build/arm build/host exe/*

.PHONY: all lib test clean
