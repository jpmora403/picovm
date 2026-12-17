#include "sd.h"
#include "page.h"
#include "vm.h"
#include <string.h>
#include "hardware/timer.h"

static sd_card_t *vm_card; // Backing store, set by page_init()

vm_err_t page_init(sd_card_t *card) {
    if (card == NULL || !card->initialized)
        return VM_ERR_CARD; // sd_init() not called, or it failed

    if (sd_capacity_bytes(card) < (uint64_t)V_MEM)
        return VM_ERR_CARD_SIZE; // Card too small to back the virtual memory

    vm_card = card;

    // Nothing resident yet: 0 is a valid frame number, so mark every page
    // explicitly. Frames start free (valid = false), but clear them too in
    // case page_init is called again
    for (uint32_t i = 0; i < PAGES; i++)
        pageTable[i].frame = NO_FRAME;
    for (uint32_t i = 0; i < NFRAMES; i++)
        frameTable[i] = (fte_t){0};
    memset(written, 0, sizeof written); // Card contents from before are ignored

    return VM_OK;
}


uint8_t frames[NFRAMES][PAGE_SIZE] __attribute__((aligned(4)));
fte_t frameTable[NFRAMES];
pte_t pageTable[PAGES];
uint8_t written[(PAGES + 7) / 8];

// Virtual page vp lives at byte vp * PAGE_SIZE on the card
void page_read(uint32_t vp, uint8_t *frame) {
    uint64_t t0 = time_us_64();
    if (sd_read(vm_card, (uint64_t)vp * PAGE_SIZE, frame, PAGE_SIZE) != SD_OK)
        panic_handler();
    vm_stats.sd_read_us += time_us_64() - t0;
    vm_stats.page_reads++;
}

void page_write(uint32_t vp, const uint8_t *frame) {
    uint64_t t0 = time_us_64();
    if (sd_write(vm_card, (uint64_t)vp * PAGE_SIZE, frame, PAGE_SIZE) != SD_OK)
        panic_handler();
    vm_stats.sd_write_us += time_us_64() - t0;
    vm_stats.writebacks++;
    written[vp / 8] |= 1u << (vp % 8);
}

uint16_t find_swap(void) {
    // Clock algorithm for eviction, approximation of LRU

    static uint16_t hand = 0;

    while (frameTable[hand].pinned || frameTable[hand].accessed) {
        frameTable[hand].accessed = false;   // second chance
        hand = (hand + 1) % NFRAMES;
    }

    uint16_t victim = hand;
    hand = (hand + 1) % NFRAMES;       // next search starts past the victim

    fte_t *fte = &frameTable[victim];

    // Write back if dirty, so the card has the latest copy (this also sets
    // the page's bit in written[], so the next page-in reads it back)
    vm_stats.evictions++;
    if (fte->dirty)
        page_write(fte->vpage, frames[victim]);

    // Unmap the evicted page, then mark the frame free
    pageTable[fte->vpage].frame = NO_FRAME;
    *fte = (fte_t){0};

    return victim;
}
