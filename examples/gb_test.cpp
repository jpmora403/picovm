// Exercises a 1 GB virtual range without filling it (writing 1 GB to the SD
// card would take over an hour): it allocates the whole range, touches one
// word in every megabyte and the very last word, and checks everything reads
// back. Build with V_MEM=1073741824:
//     make flash FW=gb_test V_MEM=1073741824
//     make monitor

#include <cstddef>
#include <cstdint>
#include "test_util.h"

static constexpr uint32_t MB = 1u << 20;

// Value stored at an address: depends on the address, so a word that ends up
// in the wrong place (or a stale page) is caught
static inline uint32_t tag(uintptr_t addr, uint32_t salt) {
    return (uint32_t)addr * 2654435761u ^ salt;
}

static uint32_t rng = 12345;
static uint32_t rnd() { rng = rng * 1664525u + 1013904223u; return rng >> 8; }

static unsigned failures;
static void check(bool ok, const char *what, const void *p) {
    if (!ok && failures++ < 10)
        printf("  FAIL: %s at %p\n", what, p);
}

// --- Phase 1: allocate the whole range in big blocks ------------------------

static void *blocks[128];
static size_t block_size[128];
static unsigned nblocks;

static void touch_block(void *b, size_t size, uint32_t salt, bool write) {
    volatile uint32_t *w = (volatile uint32_t *)b;
    size_t words = size / 4;
    // one word per megabyte, plus the block's last word
    for (size_t i = 0; i < words; i += MB / 4) {
        if (write) w[i] = tag((uintptr_t)&w[i], salt);
        else check(w[i] == tag((uintptr_t)&w[i], salt), "block word", (void *)&w[i]);
    }
    if (write) w[words - 1] = tag((uintptr_t)&w[words - 1], salt);
    else check(w[words - 1] == tag((uintptr_t)&w[words - 1], salt), "block end", (void *)&w[words - 1]);
}

static void phase_blocks() {
    printf("\n-- 1. Whole range in large blocks, one word per MB --\n");
    stdio_flush();
    vm_stats_reset();
    absolute_time_t t0 = get_absolute_time();

    // Biggest blocks first, halving down to 1 MB, until nothing fits
    size_t total = 0;
    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (size_t size = 16 * MB; size >= MB; size /= 2) {
        void *b;
        while (nblocks < 128 && (b = vm_malloc(size)) != NULL) {
            blocks[nblocks] = b;
            block_size[nblocks++] = size;
            total += size;
            if ((uintptr_t)b < lo) lo = (uintptr_t)b;
            if ((uintptr_t)b + size > hi) hi = (uintptr_t)b + size;
        }
    }
    printf("  allocated %u blocks, %u MB in total, 0x%08lx-0x%08lx\n", nblocks,
           (unsigned)(total / MB), (unsigned long)lo, (unsigned long)(hi - 1));
    check(total == VM_SIZE, "allocations don't cover the whole range", nullptr);
    check(hi == VM_BASE + VM_SIZE, "nothing allocated at the top of the range", (void *)hi);
    stdio_flush();

    for (unsigned i = 0; i < nblocks; i++)
        touch_block(blocks[i], block_size[i], 0x1111u, true);
    printf("  wrote, verifying...\n");
    stdio_flush();
    for (unsigned i = 0; i < nblocks; i++)
        touch_block(blocks[i], block_size[i], 0x1111u, false);

    // The very last word of the virtual range, through a plain pointer
    volatile uint32_t *last = (volatile uint32_t *)(VM_BASE + VM_SIZE - 4);
    check(*last == tag((uintptr_t)last, 0x1111u), "last word of the range", (void *)last);
    printf("  last word 0x%08lx: 0x%08lx\n", (unsigned long)(uintptr_t)last, (unsigned long)*last);

    print_stats("blocks", absolute_time_diff_us(t0, get_absolute_time()));
    for (unsigned i = 0; i < nblocks; i++)
        vm_free(blocks[i]);
    nblocks = 0;
}

// --- Phase 2: many small objects ------------------------------------------

static constexpr unsigned NSMALL = 6000;
static uint32_t *small[NSMALL];
static uint16_t small_words[NSMALL];

static void small_alloc(unsigned i, uint32_t salt) {
    size_t size = 16 + rnd() % 497;               // 16..512 bytes
    small[i] = (uint32_t *)vm_malloc(size);
    check(small[i] != nullptr, "small allocation failed", nullptr);
    if (!small[i]) return;
    small_words[i] = (uint16_t)(size / 4);
    volatile uint32_t *w = small[i];
    w[0] = tag((uintptr_t)&w[0], salt);
    w[small_words[i] - 1] = tag((uintptr_t)&w[small_words[i] - 1], salt);
}

static void small_check(unsigned i, uint32_t salt) {
    if (!small[i]) return;
    volatile uint32_t *w = small[i];
    check(w[0] == tag((uintptr_t)&w[0], salt), "small object start", small[i]);
    check(w[small_words[i] - 1] == tag((uintptr_t)&w[small_words[i] - 1], salt),
          "small object end", small[i]);
}

static void phase_small() {
    printf("\n-- 2. %u small objects, free half, reallocate --\n", NSMALL);
    stdio_flush();
    vm_stats_reset();
    absolute_time_t t0 = get_absolute_time();

    for (unsigned i = 0; i < NSMALL; i++)
        small_alloc(i, 0x2222u);
    for (unsigned i = 0; i < NSMALL; i++)
        small_check(i, 0x2222u);
    // free the odd ones and allocate them again (reuses the freed gaps)
    for (unsigned i = 1; i < NSMALL; i += 2) {
        vm_free(small[i]);
        small[i] = nullptr;
    }
    for (unsigned i = 1; i < NSMALL; i += 2)
        small_alloc(i, 0x3333u);
    for (unsigned i = 0; i < NSMALL; i++)
        small_check(i, (i & 1) ? 0x3333u : 0x2222u);

    uintptr_t lo = UINTPTR_MAX, hi = 0;
    for (unsigned i = 0; i < NSMALL; i++) {
        if ((uintptr_t)small[i] < lo) lo = (uintptr_t)small[i];
        if ((uintptr_t)small[i] > hi) hi = (uintptr_t)small[i];
    }
    printf("  objects span 0x%08lx-0x%08lx\n", (unsigned long)lo, (unsigned long)hi);
    print_stats("small", absolute_time_diff_us(t0, get_absolute_time()));
    for (unsigned i = 0; i < NSMALL; i++)
        vm_free(small[i]);
}

// --- Phase 3: one block as large as possible --------------------------------

static void phase_one_block() {
    printf("\n-- 3. Largest single block --\n");
    stdio_flush();
    vm_stats_reset();
    absolute_time_t t0 = get_absolute_time();

    check(vm_malloc(VM_SIZE) == nullptr, "a VM_SIZE block should not fit", nullptr);
    // Largest that fits, to 1 MB precision
    size_t size = VM_SIZE;
    void *b = nullptr;
    while (size >= MB && (b = vm_malloc(size)) == nullptr)
        size -= MB;
    check(b != nullptr, "no block of at least 1 MB", nullptr);
    if (b) {
        printf("  %u MB at %p\n", (unsigned)(size / MB), b);
        touch_block(b, size, 0x4444u, true);
        touch_block(b, size, 0x4444u, false);
        vm_free(b);
    }
    print_stats("one block", absolute_time_diff_us(t0, get_absolute_time()));
}

int main() {
    static sd_card_t card;
    test_start("gb_test", &card);

    absolute_time_t t0 = get_absolute_time();
    phase_blocks();
    phase_small();
    phase_one_block();

    printf("\n%s: %u failures, %llu s in total\n", failures ? "FAIL" : "PASS", failures,
           absolute_time_diff_us(t0, get_absolute_time()) / 1000000);
    halt();
}
