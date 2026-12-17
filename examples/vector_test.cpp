// Grows a std::vector past the RP2350's 520 KB of SRAM. With picovm's
// operator new, the vector lives in virtual memory, paged to the SD card.
// Flash with `make flash FW=vector_test`, then `make monitor`.

#include <cstdio>
#include <cstdint>
#include <vector>
#include "pico/stdlib.h"
#include "vm.h"

static constexpr std::size_t COUNT = 256 * 1024;   // 1 MB of uint32_t

int main() {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);
    printf("\n== vector test ==\n");

    static sd_card_t card;
    sd_config_t cfg = SD_CONFIG_DEFAULT;
    sd_err_t serr = sd_init(&card, &cfg);
    if (serr != SD_OK) {
        printf("sd_init failed: %s\n", sd_strerror(serr));
        return 1;
    }
    vm_err_t verr = vm_init(&card);
    if (verr != VM_OK) {
        printf("vm_init failed: %d\n", (int)verr);
        return 1;
    }
    printf("VM ready: %lu KB at 0x%08lx\n",
           (unsigned long)(VM_SIZE / 1024), (unsigned long)VM_BASE);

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

    for (;;)
        sleep_ms(1000);
}
