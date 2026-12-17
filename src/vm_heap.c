// Heap allocator for the virtual region [VM_BASE, VM_BASE + VM_SIZE).
//
// Rules for the allocator (see vm.h for the public contract):
//
//   1. Keep all bookkeeping (free lists, block sizes, bitmaps...) in normal
//      SRAM, never inside the heap. Every access to VM memory faults, so
//      in-heap headers would make each malloc/free slow, and worse: the heap
//      is locked with interrupts disabled, and a VM access with interrupts
//      disabled can't be handled (it becomes a HardFault).
//
//   2. Between heap_lock() and heap_unlock(), touch only the SRAM bookkeeping.
//      Copying or zeroing VM memory happens outside the lock (vm_calloc and
//      vm_realloc below already do this).
//
//   3. Return 8-byte aligned pointers (what malloc guarantees, and what
//      operator new relies on).
//
// Ideas for the SRAM bookkeeping: a bitmap over fixed-size chunks (16 MB in
// 64-byte chunks is 256K bits = 32 KB, plus a way to know each block's
// length), or a fixed-size array of {offset, size, used} block records.

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "vm.h"
#include "hardware/sync.h"

static bool heap_ready;   // set by vm_heap_init(); until then, use the SRAM heap

// True if p points into the virtual region (i.e. came from this heap)
static inline bool vm_owns(const void *p) {
    return (uintptr_t)p - VM_BASE < VM_SIZE;
}

// Protects the bookkeeping from interrupt handlers on this core
static inline uint32_t heap_lock(void)        { return save_and_disable_interrupts(); }
static inline void     heap_unlock(uint32_t s) { restore_interrupts(s); }

// ---------------------------------------------------------------------------
// Allocator core: TODO
// ---------------------------------------------------------------------------

void vm_heap_init(void) {
    // TODO: reset the bookkeeping so the whole region is one free block.
    //       (Anything allocated before a second vm_init() is lost.)
    heap_ready = true;
}

void *vm_malloc(size_t size) {
    if (!heap_ready)
        return malloc(size);           // before vm_init: normal SRAM heap

    void *p = NULL;
    uint32_t s = heap_lock();
    // TODO: round size up to a multiple of 8 (size 0: return NULL or a unique
    //       pointer, your choice), find a free block that fits, mark it used,
    //       and set p = (void *)(VM_BASE + offset). Return NULL if none fits.
    (void)size;
    heap_unlock(s);
    return p;
}

// Usable size of a block returned by vm_malloc (needed by vm_realloc)
static size_t vm_block_size(const void *p) {
    size_t n = 0;
    uint32_t s = heap_lock();
    // TODO: look up p's block in the bookkeeping and set n to its size
    (void)p;
    heap_unlock(s);
    return n;
}

void vm_free(void *p) {
    if (p == NULL)
        return;
    if (!vm_owns(p)) {
        free(p);                       // from the SRAM heap (strdup, pre-init...)
        return;
    }

    uint32_t s = heap_lock();
    // TODO: mark p's block free (and merge it with free neighbours)
    heap_unlock(s);
}

// ---------------------------------------------------------------------------
// Built on the core above
// ---------------------------------------------------------------------------

void *vm_calloc(size_t count, size_t size) {
    if (!heap_ready)
        return calloc(count, size);
    if (size != 0 && count > SIZE_MAX / size)
        return NULL;                   // count * size overflows

    size_t n = count * size;
    void *p = vm_malloc(n);
    if (p != NULL)
        memset(p, 0, n);               // VM access: outside the lock
    return p;
}

void *vm_realloc(void *p, size_t size) {
    if (p == NULL)
        return vm_malloc(size);
    if (size == 0) {
        vm_free(p);
        return NULL;
    }
    if (!vm_owns(p))
        return realloc(p, size);       // stays on the SRAM heap

    size_t old = vm_block_size(p);
    if (size <= old)
        return p;                      // fits already (never shrinks)

    void *q = vm_malloc(size);
    if (q == NULL)
        return NULL;                   // p is left untouched, as realloc requires
    memcpy(q, p, old);                 // VM access: outside the lock
    vm_free(p);
    return q;
}
