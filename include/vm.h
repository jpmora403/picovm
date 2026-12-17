#ifndef VM_H
#define VM_H

#include <stddef.h>
#include <stdint.h>
#include "sd.h"

#ifdef __cplusplus
extern "C" {
#endif

// Virtual memory lives at [VM_BASE, VM_BASE + VM_SIZE). Use it through
// ordinary pointers once vm_init() has succeeded, e.g.
//
//     static sd_card_t card;
//     sd_config_t cfg = SD_CONFIG_DEFAULT;
//     if (sd_init(&card, &cfg) != SD_OK) ...
//     if (vm_init(&card) != VM_OK) ...
//     volatile uint32_t *mem = (volatile uint32_t *)VM_BASE;
//     mem[1000] = 42;
//
// Pages are kept in a swap file, /picovm.swp, on the card's FAT32 or exFAT
// filesystem; vm_init creates it (VM_SIZE bytes, in one piece) or reuses it.
// The rest of the card stays usable through FatFs (ff.h): vm_init mounts the
// card if you haven't, so f_open etc. work right away.
//
// Limits:
//   - Only the core that called vm_init() can use it (the MPU is per core).
//   - Use it from thread mode only, not from interrupt handlers.
//   - Don't delete, move or resize the swap file while the VM is in use, and
//     don't write the card's blocks yourself (FatFs is fine).
//   - Contents don't persist across vm_init() calls.
#define VM_BASE 0x60000000u
#define VM_SIZE ((uint32_t)V_MEM)

typedef enum {
    VM_OK = 0,
    VM_ERR_CARD,         // card is NULL, or sd_init() wasn't called or failed
    VM_ERR_NO_FS,        // card has no FAT32/exFAT filesystem (format it)
    VM_ERR_FS,           // filesystem or card error while setting up the swap file
    VM_ERR_SWAP,         // no free space for a contiguous VM_SIZE swap file
    VM_ERR_MPU_IN_USE,   // MPU already enabled (e.g. PICO_USE_STACK_GUARDS)
    VM_ERR_MPU_REGIONS,  // MPU has too few regions
} vm_err_t;

// Text for an error code
const char *vm_strerror(vm_err_t err);

// Set up virtual memory backed by an SD card that sd_init() has already set
// up. The card must stay alive (e.g. static) for as long as the VM is used.
// Installs the MemManage handler and enables the MPU on the calling core.
vm_err_t vm_init(sd_card_t *card);

// Heap in virtual memory. Same contract as malloc/calloc/realloc/free;
// returned pointers are 8-byte aligned. Before vm_init() succeeds these fall
// back to the normal SRAM heap. vm_free/vm_realloc accept pointers from either
// heap (anything outside the virtual region goes to the real free/realloc),
// so memory from strdup() etc. can be freed with vm_free.
//
// C++: operator new/delete use these automatically.
// C:   no source changes needed; in CMake, call
//          picovm_redirect_malloc(main.c other.c ...)
//      to map malloc/calloc/realloc/free to these in those files only.
//
// Don't use VM memory for DMA or other hardware (they bypass the MPU), with
// interrupts disabled, or from the other core.
void *vm_malloc(size_t size);
void *vm_calloc(size_t count, size_t size);
void *vm_realloc(void *ptr, size_t size);
void  vm_free(void *ptr);

// Performance counters, accumulated since vm_init() or the last
// vm_stats_reset(). Times are in microseconds, measured inside the fault
// handler (exception entry and return, a few dozen cycles each, aren't
// included).
typedef struct {
    uint32_t faults;        // VM accesses handled (one per load/store instruction)
    uint32_t page_reads;    // pages read from the SD card
    uint32_t zero_fills;    // pages brought in as zeros (never written to the card)
    uint32_t evictions;     // frames reclaimed by find_swap
    uint32_t writebacks;    // dirty pages written to the SD card
    uint32_t discards;      // resident pages dropped by vm_free, never written back
    uint32_t map_reads;     // of page_reads: pages read from mmap'd files
    uint64_t handler_us;    // total time in the fault handler, SD included
    uint64_t sd_read_us;    // time in SD reads
    uint64_t sd_write_us;   // time in SD writes
} vm_stats_t;

void vm_stats_get(vm_stats_t *out);   // consistent snapshot
void vm_stats_reset(void);

// Called on a fault the VM can't handle. The library's default disables
// interrupts and loops; define your own to override it. Must not return.
__attribute__((noreturn)) void panic_handler(void);

// Internal: called from vm_fault_entry (fault_entry.S)
void vm_fault_handler(uint32_t *hw, uint32_t *saved, uint32_t exc_return, uint32_t *fpsave);

// Internal: reset the heap; called at the end of vm_init()
void vm_heap_init(void);

#ifdef __cplusplus
}
#endif

#endif // VM_H
