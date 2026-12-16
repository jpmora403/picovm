#include "sd.h"
#include "page.h"

static sd_card_t *vm_card; // Backing store, set by vm_init()

int vm_init(sd_card_t *card) {
    if (card == NULL || !card->initialized)
        return -1; // sd_init() not called, or it failed

    if (sd_capacity_bytes(card) < (uint64_t)V_MEM)
        return -1; // Card too small to back the virtual memory

    vm_card = card;
    return 0;
}


pte_t pageTable[V_MEM / PAGE_SIZE];


void vm_fault_handler() {

}
