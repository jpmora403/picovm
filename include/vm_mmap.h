// Internal: file mappings (src/vm_mmap.c), as seen by the fault path
#ifndef VM_MMAP_H
#define VM_MMAP_H

#include <stdbool.h>
#include <stdint.h>
#include "sd.h"

// Forget all mappings; the card to read mapped files from (vm_init)
void mmap_init(sd_card_t *card);

// If virtual page vp belongs to a file mapping, read its contents from the
// file into frame (zeros past the end of the file) and return true.
// Called from the fault handler: SD driver only, no FatFs.
bool mmap_fill_page(uint32_t vp, uint8_t *frame);

// Does [addr, addr + span) touch a mapping without PROT_WRITE? Inline
// check first, so stores pay nothing while there are no read-only mappings.
extern unsigned mmap_readonly_count;
bool mmap_readonly_slow(uint32_t addr, uint32_t span);
static inline bool mmap_readonly(uint32_t addr, uint32_t span) {
    return mmap_readonly_count != 0 && mmap_readonly_slow(addr, span);
}

#endif
