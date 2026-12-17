// Runs an ordinary program (int main(int argc, char **argv)) on the Pico
// with picovm set up first, so the program's source needs no changes. Used
// through the CMake function picovm_program(), which compiles this file into
// the target (so it sees the target's stdio settings, e.g. USB) and passes
// -Wl,--wrap=main: the SDK's start-up code then calls __wrap_main
// below, which calls the program's own main as __real_main.
//
// Before main: USB serial (waits for a terminal, unless NO_WAIT), a crash
// report from the previous run if there is one, the SD card (SD_CONFIG_DEFAULT,
// or define picovm_sd_config() to change it), vm_init (swap file, mounts the
// card), and argv from the ARGS string given in CMake.
//
// After main returns, or on exit()/abort()/a failed assert: open FILEs are
// flushed, files are closed, and the exit status is printed. The board then
// idles with USB alive, so `make flash` can reboot it.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/exception.h"
#include "hardware/watchdog.h"
#include "vm.h"
#include "fs_posix.h"

// From the file picovm_program() generates for the target
extern const char picovm_program_name[];
extern const char picovm_program_args[];
extern const int picovm_program_wait;

int __real_main(int argc, char **argv);

// Override to change the SD card's pins or clock
__attribute__((weak)) void picovm_sd_config(sd_config_t *cfg) {
    (void)cfg;
}

__attribute__((noreturn)) static void idle(void) {
    stdio_flush();
    for (;;)
        sleep_ms(1000);
}

// ---------------------------------------------------------------------------
// Crash report: a panic or HardFault can't print (USB needs interrupts), so
// the details go in watchdog scratch registers 0-3 (the SDK uses 4-7) and the
// board reboots. The next start prints them instead of running the program.
// ---------------------------------------------------------------------------

#define REG(a) (*(volatile uint32_t *)(a))
#define CFSR   REG(0xE000ED28)
#define HFSR   REG(0xE000ED2C)
#define MMFAR  REG(0xE000ED34)
#define BFAR   REG(0xE000ED38)
#define CRASH_MAGIC     0xC0DE0000u
#define CRASH_PANIC     1u
#define CRASH_HARDFAULT 2u

__attribute__((noreturn)) static void save_crash_and_reboot(uint32_t kind, uint32_t where) {
    uint32_t cfsr = CFSR;
    watchdog_hw->scratch[0] = CRASH_MAGIC | kind;
    watchdog_hw->scratch[1] = where;
    watchdog_hw->scratch[2] = cfsr;
    watchdog_hw->scratch[3] = (cfsr & (1u << 7)) ? MMFAR : (cfsr & (1u << 15)) ? BFAR : 0;
    watchdog_reboot(0, 0, 0);
    for (;;) { }
}

// Replaces the library's default (which hangs with USB dead)
void panic_handler(void) {
    save_crash_and_reboot(CRASH_PANIC, (uint32_t)__builtin_return_address(0));
}

void picovm_hardfault_c(uint32_t *frame) {
    save_crash_and_reboot(CRASH_HARDFAULT | ((HFSR & (1u << 30)) ? 0x100 : 0), frame[6]);
}

__attribute__((naked)) static void hardfault_entry(void) {
    __asm volatile (
        "tst   lr, #4             \n"
        "ite   eq                 \n"
        "mrseq r0, msp            \n"
        "mrsne r0, psp            \n"
        "b     picovm_hardfault_c \n");
}

static bool report_crash(void) {
    uint32_t tag = watchdog_hw->scratch[0];
    if ((tag & 0xFFFF0000u) != CRASH_MAGIC)
        return false;
    watchdog_hw->scratch[0] = 0;
    uint32_t kind = tag & 0xFF, where = watchdog_hw->scratch[1];
    printf("\n!! The previous run crashed: %s%s\n",
           kind == CRASH_PANIC ? "picovm panic" : "HardFault",
           (tag & 0x100) ? " (escalated from another fault)" : "");
    printf("   %s 0x%08lx, CFSR 0x%08lx, fault address 0x%08lx\n",
           kind == CRASH_PANIC ? "called from" : "PC", (unsigned long)where,
           (unsigned long)watchdog_hw->scratch[2], (unsigned long)watchdog_hw->scratch[3]);
    printf("   arm-none-eabi-addr2line -e build/pico/%s.elf 0x%08lx\n",
           picovm_program_name, (unsigned long)where);
    printf("Not running it again: flash again (make flash FW=%s) to retry.\n", picovm_program_name);
    return true;
}

// ---------------------------------------------------------------------------
// Exit
// ---------------------------------------------------------------------------

static bool program_started;

// Replaces the SDK's _exit, which stops on a breakpoint (a HardFault without
// a debugger). The SDK's exit() calls this directly, skipping the C library's
// clean-up, so the open FILEs are flushed here.
void _exit(int status) {
    if (program_started) {
        fflush(NULL);                  // FILE buffers -> FatFs
        fs_posix_reset();              // close files: data and sizes reach the card
        printf("\n[%s exited with status %d]\n", picovm_program_name, status);
    }
    idle();
}

// ---------------------------------------------------------------------------
// Command line: words split on spaces; "double" and 'single' quotes group,
// backslash escapes the next character (not inside single quotes)
// ---------------------------------------------------------------------------

#ifndef PICOVM_MAX_ARGS
#define PICOVM_MAX_ARGS 64
#endif

static int split_args(char *s, char **argv, int max) {
    int argc = 0;
    char *out = s;
    while (*s) {
        while (*s == ' ' || *s == '\t' || *s == '\n')
            s++;
        if (!*s)
            break;
        if (argc == max)
            break;
        argv[argc++] = out;
        char quote = 0;
        while (*s && (quote || (*s != ' ' && *s != '\t' && *s != '\n'))) {
            if (quote && *s == quote) {
                quote = 0;
                s++;
            } else if (!quote && (*s == '"' || *s == '\'')) {
                quote = *s++;
            } else if (*s == '\\' && quote != '\'' && s[1]) {
                *out++ = s[1];
                s += 2;
            } else {
                *out++ = *s++;
            }
        }
        if (*s)
            s++;                       // past the separator
        *out++ = '\0';
    }
    return argc;
}

int __wrap_main(void) {
    stdio_init_all();
#if LIB_PICO_STDIO_USB
    if (picovm_program_wait) {
        while (!stdio_usb_connected())
            sleep_ms(100);
        sleep_ms(100);
    }
#endif
    if (report_crash())
        idle();
    exception_set_exclusive_handler(HARDFAULT_EXCEPTION, hardfault_entry);

    static sd_card_t card;
    sd_config_t cfg = SD_CONFIG_DEFAULT;
    picovm_sd_config(&cfg);
    sd_err_t serr = sd_init(&card, &cfg);
    if (serr != SD_OK) {
        printf("picovm: SD card: %s\n", sd_strerror(serr));
        idle();
    }
    vm_err_t verr = vm_init(&card);
    if (verr != VM_OK) {
        printf("picovm: %s\n", vm_strerror(verr));
        idle();
    }

    static char *argv[PICOVM_MAX_ARGS + 2];
    char *line = strdup(picovm_program_args);     // split in place; SRAM heap
    if (!line)
        idle();
    argv[0] = (char *)picovm_program_name;
    int argc = 1 + split_args(line, argv + 1, PICOVM_MAX_ARGS);
    argv[argc] = NULL;

    printf("$ %s %s\n", picovm_program_name, picovm_program_args);
    stdio_flush();
    program_started = true;
    exit(__real_main(argc, argv));
}
