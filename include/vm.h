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
// Limits:
//   - Only the core that called vm_init() can use it (the MPU is per core).
//   - Use it from thread mode only, not from interrupt handlers.
//   - Don't use the SD card yourself afterwards: the VM owns it.
//   - Contents don't persist across vm_init() calls.
#define VM_BASE 0x60000000u
#define VM_SIZE ((uint32_t)V_MEM)

typedef enum {
    VM_OK = 0,
    VM_ERR_CARD,         // card is NULL, or sd_init() wasn't called or failed
    VM_ERR_CARD_SIZE,    // card smaller than VM_SIZE
    VM_ERR_MPU_IN_USE,   // MPU already enabled (e.g. PICO_USE_STACK_GUARDS)
    VM_ERR_MPU_REGIONS,  // MPU has too few regions
} vm_err_t;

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

// Called on a fault the VM can't handle. The library's default disables
// interrupts and loops; define your own to override it. Must not return.
__attribute__((noreturn)) void panic_handler(void);

// Internal: called from vm_fault_entry (fault_entry.S)
void vm_fault_handler(uint32_t *hw, uint32_t *saved, uint32_t exc_return);

// Internal: reset the heap; called at the end of vm_init()
void vm_heap_init(void);

#ifdef __cplusplus
}
#endif

#endif // VM_H
