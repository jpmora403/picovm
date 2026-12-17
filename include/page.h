#ifndef PAGE_H
#define PAGE_H

#ifndef PAGE_SIZE
#error "PAGE_SIZE is not defined. Define it in the compile command (using -D) in multiples of 512 bytes"
#endif

#ifndef V_MEM
#error "Please define amount of dedicated virtual memory using -DV_MEM=, in multiples of PAGE_SIZE"
#endif

#ifndef P_MEM
#error "Please define amount of physical RAM for page frames using -DP_MEM=, in multiples of PAGE_SIZE"
#endif

#if (V_MEM % PAGE_SIZE) || (P_MEM % PAGE_SIZE)
#error "V_MEM and P_MEM must be multiples of PAGE_SIZE"
#endif

#include "sd.h"
#include "vm.h"   // VM_BASE, VM_SIZE

#define PAGES    (V_MEM / PAGE_SIZE)  // Virtual pages
#define NFRAMES  (P_MEM / PAGE_SIZE)  // Physical frames
#define NO_FRAME 0xFFFFu              // pte_t.frame of a page that isn't resident

#if NFRAMES < 2
#error "P_MEM must hold at least 2 pages: one access can need 2 resident at once"
#endif

#if NFRAMES >= NO_FRAME
#error "P_MEM / PAGE_SIZE must be less than 65535 (frame numbers are 16-bit)"
#endif

typedef struct pte { // Page table entry
    uint16_t frame; // Index into frames[] / frameTable[], NO_FRAME if not resident
} pte_t;

typedef struct fte { // Frame-table entry
    uint32_t vpage; // Virtual page held in this frame (only if valid)
    bool valid;     // Frame holds a page; false (zero-initialized) = free
    bool pinned;
    bool dirty;
    bool accessed;
} fte_t;

// Page frames: frames[i] holds the data, frameTable[i] describes it
extern uint8_t frames[NFRAMES][PAGE_SIZE];
extern fte_t frameTable[NFRAMES];

extern pte_t pageTable[PAGES];

// Bit map, keeping track of pages that have been written to the SD card:
// bit (vp % 8) of written[vp / 8]. A page whose bit is clear is zero-filled
// on page-in instead of read from the card.
extern uint8_t written[(PAGES + 7) / 8];

// Copy virtual page vp between the SD card and a frame (PAGE_SIZE bytes).
// page_write also sets vp's bit in written[]. Both panic on an SD error.
void page_read(uint32_t vp, uint8_t *frame);
void page_write(uint32_t vp, const uint8_t *frame);

// Pick a frame to evict and free it for reuse: skip pinned frames, write the
// frame back with page_write() if dirty, and set the evicted page's
// pageTable entry to NO_FRAME. Returns the freed frame's number.
uint16_t find_swap(void);

// Counters, updated by the fault path (defined in vm.c)
extern vm_stats_t vm_stats;

// Check the card and reset the page and frame tables; called by vm_init()
vm_err_t page_init(sd_card_t *card);

#endif // PAGE_H
