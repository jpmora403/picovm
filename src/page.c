#include "sd.h"

const int PAGES = (card.block_count * BLOCK_SIZE) / PAGE_SIZE;

pte_t pageTable[(SD_BLOCK_SIZE * card.block_count) / PAGE_SIZE];


void vm_fault_handler() {

}
