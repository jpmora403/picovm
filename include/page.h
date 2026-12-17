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
#define NO_FRAME 0xFFFFu              // "no frame": page not resident / end of chain

#if NFRAMES < 2
#error "P_MEM must hold at least 2 pages: one access can need 2 resident at once"
#endif

#if NFRAMES >= NO_FRAME
#error "P_MEM / PAGE_SIZE must be less than 65535 (frame numbers are 16-bit)"
#endif

typedef struct fte { // Frame-table entry
    uint32_t vpage; // Virtual page held in this frame (only if valid)
    uint16_t next;  // Next frame in the same hash bucket, NO_FRAME at the end
    bool valid;     // Frame holds a page; false (zero-initialized) = free
    bool pinned;
    bool dirty;
    bool accessed;
} fte_t;

// Page frames: frames[i] holds the data, frameTable[i] describes it
extern uint8_t frames[NFRAMES][PAGE_SIZE];
extern fte_t frameTable[NFRAMES];

// Inverted page table: which frame holds a virtual page is found by hashing
// the page number to a bucket, then following that bucket's chain of frames
// (linked through fte_t.next). Its size depends on the number of frames, not
// on V_MEM, so a large virtual range costs no extra SRAM here.
#define IPT_BUCKETS (2 * NFRAMES)     // ~0.5 frames per bucket: chains stay short
extern uint16_t ipt_bucket[IPT_BUCKETS];

static inline uint32_t ipt_hash(uint32_t vp) {
    // Multiplicative hash; take high bits so strided page numbers spread out
    return ((vp * 2654435761u) >> 16) % IPT_BUCKETS;
}

// Frame holding virtual page vp, or NO_FRAME if it isn't resident
static inline uint16_t page_lookup(uint32_t vp) {
    uint16_t f = ipt_bucket[ipt_hash(vp)];
    while (f != NO_FRAME && frameTable[f].vpage != vp)
        f = frameTable[f].next;
    return f;
}

// Record that free frame f now holds page vp (clean, not accessed or pinned)
void page_map(uint32_t vp, uint16_t f);

// Bit map, keeping track of pages that have been written to the SD card:
// bit (vp % 8) of written[vp / 8]. A page whose bit is clear is zero-filled
// on page-in instead of read from the card.
extern uint8_t written[(PAGES + 7) / 8];

// Copy virtual page vp between the SD card and a frame (PAGE_SIZE bytes).
// page_write also sets vp's bit in written[]. Both panic on an SD error.
void page_read(uint32_t vp, uint8_t *frame);
void page_write(uint32_t vp, const uint8_t *frame);

// Pick a frame to evict and free it for reuse: skip pinned frames, write the
// frame back with page_write() if dirty, and remove the evicted page from the
// inverted page table. Returns the freed frame's number.
uint16_t find_swap(void);

// Forget the contents of virtual pages [first, first + count), whose memory
// was freed: drop the ones in RAM without writing them back, and clear their
// written[] bits so their next use starts as zeros instead of an SD read.
// Called by vm_free with interrupts disabled (which also keeps the fault
// handler out); touches only SRAM.
void page_discard(uint32_t first, uint32_t count);

// Counters, updated by the fault path (defined in vm.c)
extern vm_stats_t vm_stats;

// Check the card and reset the page and frame tables; called by vm_init()
void page_init(sd_card_t *card, uint32_t first_block);

#endif // PAGE_H
