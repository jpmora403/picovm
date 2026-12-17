// Shared pieces of the test firmware in examples/: crash reporting, halting,
// printing the VM counters, and the common start-up (USB, SD card, vm_init).
// Header-only; include it from exactly one file per firmware.
#pragma once

#include <cstdio>
#include <cstdint>
#include "pico/stdlib.h"
#include "hardware/exception.h"
#include "hardware/watchdog.h"
#include "vm.h"

// Print the VM counters for one phase of the test
static void print_stats(const char *phase, uint64_t wall_us) {
    vm_stats_t st;
    vm_stats_get(&st);
    uint64_t sd_us = st.sd_read_us + st.sd_write_us;
    uint64_t emu_us = st.handler_us > sd_us ? st.handler_us - sd_us : 0;
    printf("  [%s] wall %llu ms\n", phase, wall_us / 1000);
    printf("    faults %lu, page reads %lu (%lu from mapped files), zero fills %lu, evictions %lu, writebacks %lu, discards %lu\n",
           (unsigned long)st.faults, (unsigned long)st.page_reads, (unsigned long)st.map_reads,
           (unsigned long)st.zero_fills, (unsigned long)st.evictions,
           (unsigned long)st.writebacks, (unsigned long)st.discards);
    printf("    in handler %llu ms: SD read %llu ms, SD write %llu ms, emulation %llu ms\n",
           st.handler_us / 1000, st.sd_read_us / 1000, st.sd_write_us / 1000, emu_us / 1000);
    if (st.faults)
        printf("    per fault: %.2f us emulation, %.2f us overall in handler\n",
               (double)emu_us / st.faults, (double)st.handler_us / st.faults);
    if (st.page_reads)
        printf("    per page read: %llu us", st.sd_read_us / st.page_reads);
    if (st.writebacks)
        printf("%s per writeback: %llu us", st.page_reads ? "," : "   ",
               st.sd_write_us / st.writebacks);
    if (st.page_reads || st.writebacks)
        printf("\n");
    printf("    outside handler (your code + exception entry/exit): %llu ms\n",
           wall_us > st.handler_us ? (wall_us - st.handler_us) / 1000 : 0);
    stdio_flush();
}

// Stop without returning from main: returning calls exit(), which hits a
// breakpoint (a HardFault without a debugger) before USB sends the output.
[[noreturn]] static void halt() {
    stdio_flush();
    for (;;)
        sleep_ms(1000);
}

// ---------------------------------------------------------------------------
// Crash report. A panic or HardFault can't print (USB needs interrupts), so
// it saves the details in watchdog scratch registers 0-3, which survive a
// watchdog reboot (the SDK uses 4-7), and resets the board. The next boot
// prints the report instead of running the test. USB stays usable, so
// `make flash` can still reboot the board.
// ---------------------------------------------------------------------------

#define REG(a) (*(volatile uint32_t *)(a))
#define CFSR   REG(0xE000ED28)
#define HFSR   REG(0xE000ED2C)
#define MMFAR  REG(0xE000ED34)
#define BFAR   REG(0xE000ED38)

static constexpr uint32_t CRASH_MAGIC = 0xC0DE0000u;
enum : uint32_t { CRASH_PANIC = 1, CRASH_HARDFAULT = 2 };

[[noreturn]] static void save_crash_and_reboot(uint32_t kind, uint32_t where) {
    uint32_t cfsr = CFSR;
    watchdog_hw->scratch[0] = CRASH_MAGIC | kind;
    watchdog_hw->scratch[1] = where;
    watchdog_hw->scratch[2] = cfsr;
    // Faulting data address, if the CPU recorded one (MemManage, else bus)
    watchdog_hw->scratch[3] = (cfsr & (1u << 7)) ? MMFAR : (cfsr & (1u << 15)) ? BFAR : 0;
    watchdog_reboot(0, 0, 0);
    for (;;) { }
}

// Overrides the library's default (which just hangs). `where` is the call
// site in the library, i.e. which check failed.
extern "C" void panic_handler(void) {
    save_crash_and_reboot(CRASH_PANIC, (uint32_t)__builtin_return_address(0));
}

// HardFault: `where` is the PC of the instruction that faulted
extern "C" void hardfault_c(uint32_t *frame) {
    save_crash_and_reboot(CRASH_HARDFAULT | (HFSR & (1u << 30) ? 0x100 : 0), frame[6]);
}

extern "C" __attribute__((naked)) void hardfault_entry(void) {
    __asm volatile (
        "tst   lr, #4      \n"
        "ite   eq          \n"
        "mrseq r0, msp     \n"
        "mrsne r0, psp     \n"
        "b     hardfault_c \n");
}

// Prints and clears a saved crash report. Returns true if there was one.
static bool report_crash(const char *name) {
    uint32_t tag = watchdog_hw->scratch[0];
    if ((tag & 0xFFFF0000u) != CRASH_MAGIC)
        return false;
    uint32_t kind = tag & 0xFF;
    bool forced = tag & 0x100;
    uint32_t where = watchdog_hw->scratch[1];
    uint32_t cfsr  = watchdog_hw->scratch[2];
    uint32_t addr  = watchdog_hw->scratch[3];
    watchdog_hw->scratch[0] = 0;

    printf("\n!! Previous run crashed: %s%s\n",
           kind == CRASH_PANIC ? "panic_handler" : "HardFault",
           forced ? " (escalated from another fault)" : "");
    printf("   %s 0x%08lx\n", kind == CRASH_PANIC ? "called from" : "PC",
           (unsigned long)where);
    printf("   CFSR 0x%08lx, fault address 0x%08lx\n",
           (unsigned long)cfsr, (unsigned long)addr);
    printf("   Find the line: arm-none-eabi-addr2line -e build/pico/%s.elf 0x%08lx\n",
           name, (unsigned long)where);
    printf("Not rerunning. Flash again (make flash FW=%s) to retry.\n", name);
    return true;
}

// Common start-up: wait for a terminal, print the banner, show (and stop on)
// a saved crash report, install the HardFault handler, then bring up the SD
// card and the VM. Halts with a message on any failure.
static void test_start(const char *name, sd_card_t *card) {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);
    printf("\n== %s ==\n", name);

    if (report_crash(name))
        halt();
    exception_set_exclusive_handler(HARDFAULT_EXCEPTION, hardfault_entry);

    sd_config_t cfg = SD_CONFIG_DEFAULT;
    printf("sd_init...\n");
    stdio_flush();
    sd_err_t serr = sd_init(card, &cfg);
    if (serr != SD_OK) {
        printf("sd_init failed: %s\n", sd_strerror(serr));
        halt();
    }
    printf("Card: %s, %lu MB\nvm_init...\n", sd_type_name(card->type),
           (unsigned long)(sd_capacity_bytes(card) >> 20));
    stdio_flush();
    vm_err_t verr = vm_init(card);
    if (verr != VM_OK) {
        printf("vm_init failed: %s\n", vm_strerror(verr));
        halt();
    }
    printf("VM ready: %lu KB at 0x%08lx\n",
           (unsigned long)(VM_SIZE / 1024), (unsigned long)VM_BASE);
    stdio_flush();
}
