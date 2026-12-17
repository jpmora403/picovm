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

    // Nothing resident yet: every bucket empty (0 is a valid frame number, so
    // they need NO_FRAME explicitly). Frames start free (valid = false), but
    // clear them too in case page_init is called again
    for (uint32_t i = 0; i < IPT_BUCKETS; i++)
        ipt_bucket[i] = NO_FRAME;
    for (uint32_t i = 0; i < NFRAMES; i++)
        frameTable[i] = (fte_t){0};
    memset(written, 0, sizeof written); // Card contents from before are ignored

    return VM_OK;
}


uint8_t frames[NFRAMES][PAGE_SIZE] __attribute__((aligned(4)));
fte_t frameTable[NFRAMES];
uint16_t ipt_bucket[IPT_BUCKETS];
uint8_t written[(PAGES + 7) / 8];

void page_map(uint32_t vp, uint16_t f) {
    uint32_t b = ipt_hash(vp);
    frameTable[f] = (fte_t){ .vpage = vp, .next = ipt_bucket[b], .valid = true };
    ipt_bucket[b] = f;                 // insert at the head of the chain
}

// Remove frame f (which must be mapped) from its bucket's chain
static void page_unmap(uint16_t f) {
    uint16_t *link = &ipt_bucket[ipt_hash(frameTable[f].vpage)];
    while (*link != f) {
        if (*link == NO_FRAME)
            panic_handler();           // not in its chain: tables corrupted
        link = &frameTable[*link].next;
    }
    *link = frameTable[f].next;
}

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

void page_discard(uint32_t first, uint32_t count) {
    uint32_t end = first + count;

    // Resident pages: look through the frames (there are few) rather than
    // the pages (a freed block can span hundreds of thousands)
    for (uint16_t f = 0; f < NFRAMES; f++) {
        fte_t *fte = &frameTable[f];
        if (fte->valid && !fte->pinned && fte->vpage >= first && fte->vpage < end) {
            page_unmap(f);
            *fte = (fte_t){0};             // free, contents dropped
            vm_stats.discards++;
        }
    }

    // written[] bits, a whole byte at a time where possible
    uint32_t vp = first;
    while (vp < end && (vp & 7))
        written[vp / 8] &= ~(1u << (vp % 8)), vp++;
    if (end - vp >= 8) {
        uint32_t bytes = (end - vp) / 8;
        memset(&written[vp / 8], 0, bytes);
        vp += bytes * 8;
    }
    while (vp < end)
        written[vp / 8] &= ~(1u << (vp % 8)), vp++;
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
    page_unmap(victim);
    *fte = (fte_t){0};

    return victim;
}
