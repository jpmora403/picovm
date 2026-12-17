// Grows a std::vector past the RP2350's 520 KB of SRAM. With picovm's
// operator new, the vector lives in virtual memory, paged to the SD card.
// Flash with `make flash FW=vector_test`, then `make monitor`.

#include <vector>
#include "test_util.h"

static constexpr std::size_t COUNT = 256 * 1024;   // 1 MB of uint32_t

int main() {
    static sd_card_t card;
    test_start("vector_test", &card);

    // First touch of virtual memory, outside any container
    printf("Direct access test...\n");
    stdio_flush();
    volatile uint32_t *probe = (volatile uint32_t *)VM_BASE;
    probe[0] = 0x12345678u;
    printf("  read back 0x%08lx\n", (unsigned long)probe[0]);
    stdio_flush();

    vm_stats_reset();
    absolute_time_t t0 = get_absolute_time();
    std::vector<uint32_t> v;
    for (std::size_t i = 0; i < COUNT; i++) {
        v.push_back((uint32_t)(i * 2654435761u));   // not just i, to catch mix-ups
        if ((i & (i - 1)) == 0 && i >= 1024)        // powers of two
            printf("  %7u elements, %4u KB, data at %p\n",
                   (unsigned)i, (unsigned)(i * 4 / 1024), (void *)v.data());
    }
    uint64_t fill_us = absolute_time_diff_us(t0, get_absolute_time());
    printf("Filled %u elements (%u KB) in %llu ms\n", (unsigned)v.size(),
           (unsigned)(v.size() * 4 / 1024), fill_us / 1000);
    print_stats("fill", fill_us);

    vm_stats_reset();
    t0 = get_absolute_time();
    std::size_t bad = 0;
    for (std::size_t i = 0; i < v.size(); i++) {
        if (v[i] != (uint32_t)(i * 2654435761u)) {
            if (bad++ < 10)
                printf("  mismatch at %u: 0x%08lx\n", (unsigned)i, (unsigned long)v[i]);
        }
    }
    uint64_t verify_us = absolute_time_diff_us(t0, get_absolute_time());
    printf("Verified in %llu ms: %s (%u bad)\n", verify_us / 1000,
           bad ? "FAIL" : "PASS", (unsigned)bad);
    print_stats("verify", verify_us);
    halt();
}
