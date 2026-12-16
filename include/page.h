#ifndef PAGE_H
#define PAGE_H

#ifndef PAGE_SIZE
#error "PAGE_SIZE is not defined. Define it in the compile command (using -D) in multiples of 512 bytes"
#endif

#ifndef V_MEM
#error "Please define amount of dedicated virtual memory using -DV_MEM=, in multiples of PAGE_SIZE"
#endif

#include "sd.h"

extern const int PAGES; // Define as (card.block_count * BLOCK_SIZE) / PAGE_SIZE;

typedef struct pte { // Page table entry
    uint8_t* frame; // NULL if not resident in memory
    bool accessed;
    bool dirty;
} pte_t;

typedef struct fte { // Frame-table entry
    uint8_t* vpage; // NULL if empty slot
    bool empty;
    bool pinned;
    bool dirty;
    bool accessed;
} fte_t;

extern fte_t frameTable[]; // Define with size (DED_MEM / PAGE_SIZE)

extern pte_t pageTable[]; // Define with size (SD_BLOCK_SIZE * card.block_count) / PAGE_SIZE

// Bit map, keeping track of pages that have been written to 
extern uint8_t written[]; // Define with size PAGES/8

// Hands the library an SD card that sd_init() has already set up. Call once,
// before any virtual memory access. The card must stay alive (e.g. static)
// for as long as the VM is used. Returns 0 on success, -1 if the card is NULL,
// not initialized, or smaller than V_MEM.
int vm_init(sd_card_t *card);

#endif // PAGE_H
