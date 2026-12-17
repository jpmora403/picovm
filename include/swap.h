// Internal: the VM's swap file (src/swap.c)
#ifndef SWAP_H
#define SWAP_H

#include <stdint.h>
#include "sd.h"
#include "vm.h"

// Path of the swap file on the card
#ifndef VM_SWAP_FILE
#define VM_SWAP_FILE "/picovm.swp"
#endif

// Find or create the swap file: VM_SIZE bytes, contiguous on the card.
// Mounts the card if the program hasn't. On success, *first_block is the
// card block where the file (and so virtual page 0) starts.
vm_err_t swap_open(sd_card_t *card, uint32_t *first_block);

#endif
