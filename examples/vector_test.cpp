// Grows a std::vector past the RP2350's 520 KB of SRAM. With picovm's
// operator new, the vector lives in virtual memory, paged to the SD card.
// Flash with `make flash FW=vector_test`, then `make monitor`.

#include <cstdio>
#include <cstdint>
#include <vector>
#include "pico/stdlib.h"
#include "hardware/exception.h"
#include "hardware/watchdog.h"
#include "vm.h"

static constexpr std::size_t COUNT = 256 * 1024;   // 1 MB of uint32_t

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
static bool report_crash() {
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
    printf("   Find the line: arm-none-eabi-addr2line -e build/pico/vector_test.elf 0x%08lx\n",
           (unsigned long)where);
    printf("Not rerunning. Flash again (make flash FW=vector_test) to retry.\n");
    return true;
}

int main() {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);
    printf("\n== vector test ==\n");

    if (report_crash())
        halt();
    exception_set_exclusive_handler(HARDFAULT_EXCEPTION, hardfault_entry);

    static sd_card_t card;
    sd_config_t cfg = SD_CONFIG_DEFAULT;
    printf("sd_init...\n");
    stdio_flush();
    sd_err_t serr = sd_init(&card, &cfg);
    if (serr != SD_OK) {
        printf("sd_init failed: %s\n", sd_strerror(serr));
        halt();
    }
    printf("Card: %s, %lu MB\nvm_init...\n", sd_type_name(card.type),
           (unsigned long)(sd_capacity_bytes(&card) >> 20));
    stdio_flush();
    vm_err_t verr = vm_init(&card);
    if (verr != VM_OK) {
        printf("vm_init failed: %d\n", (int)verr);
        halt();
    }
    printf("VM ready: %lu KB at 0x%08lx\n",
           (unsigned long)(VM_SIZE / 1024), (unsigned long)VM_BASE);
    stdio_flush();

    // First touch of virtual memory, outside any container
    printf("Direct access test...\n");
    stdio_flush();
    volatile uint32_t *probe = (volatile uint32_t *)VM_BASE;
    probe[0] = 0x12345678u;
    printf("  read back 0x%08lx\n", (unsigned long)probe[0]);
    stdio_flush();

    absolute_time_t t0 = get_absolute_time();
    std::vector<uint32_t> v;
    for (std::size_t i = 0; i < COUNT; i++) {
        v.push_back((uint32_t)(i * 2654435761u));   // not just i, to catch mix-ups
        if ((i & (i - 1)) == 0 && i >= 1024)        // powers of two
            printf("  %7u elements, %4u KB, data at %p\n",
                   (unsigned)i, (unsigned)(i * 4 / 1024), (void *)v.data());
    }
    printf("Filled %u elements (%u KB) in %llu ms\n", (unsigned)v.size(),
           (unsigned)(v.size() * 4 / 1024),
           absolute_time_diff_us(t0, get_absolute_time()) / 1000);

    t0 = get_absolute_time();
    std::size_t bad = 0;
    for (std::size_t i = 0; i < v.size(); i++) {
        if (v[i] != (uint32_t)(i * 2654435761u)) {
            if (bad++ < 10)
                printf("  mismatch at %u: 0x%08lx\n", (unsigned)i, (unsigned long)v[i]);
        }
    }
    printf("Verified in %llu ms: %s (%u bad)\n",
           absolute_time_diff_us(t0, get_absolute_time()) / 1000,
           bad ? "FAIL" : "PASS", (unsigned)bad);
    halt();
}
