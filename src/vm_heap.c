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
// Allocator core: chunk bitmaps
//
// The region is divided into VM_HEAP_CHUNK-byte chunks. Two bitmaps in SRAM
// describe them:
//   used[]   bit set = chunk belongs to an allocated block
//   start[]  bit set = chunk is the first chunk of an allocated block
// A block is its start chunk plus the used chunks after it, up to the next
// start bit or free chunk. Freeing just clears bits, so free neighbours merge
// automatically. Allocation is next-fit: search from where the last block
// ended, then wrap around once.
//
// SRAM cost: 2 bits per chunk. 16 MB in 64-byte chunks = 2 x 32 KB. A larger
// chunk (e.g. -DVM_HEAP_CHUNK=128) halves that, but rounds every allocation
// up further.
// ---------------------------------------------------------------------------

#ifndef VM_HEAP_CHUNK
#define VM_HEAP_CHUNK 64u
#endif
#if (VM_HEAP_CHUNK < 8) || (VM_HEAP_CHUNK & (VM_HEAP_CHUNK - 1))
#error "VM_HEAP_CHUNK must be a power of two, at least 8 (malloc alignment)"
#endif

#define NCHUNKS (VM_SIZE / VM_HEAP_CHUNK)
#define NWORDS  ((NCHUNKS + 31) / 32)

static uint32_t used[NWORDS];
static uint32_t start[NWORDS];
static uint32_t rover;   // chunk where the next search begins

static inline bool bit(const uint32_t *map, uint32_t i) { return map[i >> 5] & (1u << (i & 31)); }
static inline void bit_set(uint32_t *map, uint32_t i)   { map[i >> 5] |= 1u << (i & 31); }
static inline void bit_clr(uint32_t *map, uint32_t i)   { map[i >> 5] &= ~(1u << (i & 31)); }

// Set or clear bits [i, i + n) of used[], a whole word at a time where possible
static void used_range(uint32_t i, uint32_t n, bool value) {
    uint32_t end = i + n;
    while (i < end) {
        if ((i & 31) == 0 && end - i >= 32) {
            used[i >> 5] = value ? 0xFFFFFFFFu : 0;
            i += 32;
        } else {
            if (value) bit_set(used, i); else bit_clr(used, i);
            i++;
        }
    }
}

// First run of n free chunks starting in [from, to), or -1. Skips whole
// words that are all used or all free.
static int32_t find_free_run(uint32_t n, uint32_t from, uint32_t to) {
    uint32_t run = 0, run_start = from;
    uint32_t i = from;
    while (i < to) {
        if ((i & 31) == 0 && to - i >= 32) {
            uint32_t w = used[i >> 5];
            if (w == 0xFFFFFFFFu) {            // all used
                run = 0;
                i += 32;
                continue;
            }
            if (w == 0) {                      // all free
                if (run == 0) run_start = i;
                run += 32;
                i += 32;
                if (run >= n) return (int32_t)run_start;
                continue;
            }
        }
        if (bit(used, i)) {
            run = 0;
        } else {
            if (run == 0) run_start = i;
            if (++run >= n) return (int32_t)run_start;
        }
        i++;
    }
    return -1;
}

// Chunk index of p, which must be the start of an allocated block. Anything
// else (a pointer into the middle of a block, a double free) is a bug in the
// caller: panic rather than corrupt the heap.
static uint32_t block_index(const void *p) {
    uint32_t off = (uint32_t)((uintptr_t)p - VM_BASE);
    uint32_t i = off / VM_HEAP_CHUNK;
    if (off % VM_HEAP_CHUNK || !bit(start, i) || !bit(used, i))
        panic_handler();
    return i;
}

// Length in chunks of the block starting at chunk i
static uint32_t block_chunks(uint32_t i) {
    uint32_t j = i + 1;
    while (j < NCHUNKS) {
        if ((j & 31) == 0 && NCHUNKS - j >= 32
            && used[j >> 5] == 0xFFFFFFFFu && start[j >> 5] == 0) {
            j += 32;                           // whole word inside this block
            continue;
        }
        if (!bit(used, j) || bit(start, j))
            break;
        j++;
    }
    return j - i;
}

void vm_heap_init(void) {
    uint32_t s = heap_lock();
    memset(used, 0, sizeof used);      // SRAM only: fine under the lock
    memset(start, 0, sizeof start);
    rover = 0;
    heap_ready = true;
    heap_unlock(s);
}

void *vm_malloc(size_t size) {
    if (!heap_ready)
        return malloc(size);           // before vm_init: normal SRAM heap
    if (size == 0 || size > VM_SIZE)
        return NULL;                   // C allows NULL for size 0

    uint32_t n = (uint32_t)((size + VM_HEAP_CHUNK - 1) / VM_HEAP_CHUNK);

    uint32_t s = heap_lock();
    int32_t found = find_free_run(n, rover, NCHUNKS);
    if (found < 0)
        found = find_free_run(n, 0, NCHUNKS);   // wrap around
    if (found >= 0) {
        uint32_t i = (uint32_t)found;
        used_range(i, n, true);
        bit_set(start, i);
        rover = (i + n < NCHUNKS) ? i + n : 0;
    }
    heap_unlock(s);

    if (found < 0)
        return NULL;
    return (void *)(uintptr_t)(VM_BASE + (uint32_t)found * VM_HEAP_CHUNK);
}

// Usable size of a block returned by vm_malloc (needed by vm_realloc)
static size_t vm_block_size(const void *p) {
    uint32_t s = heap_lock();
    size_t n = (size_t)block_chunks(block_index(p)) * VM_HEAP_CHUNK;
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
    uint32_t i = block_index(p);
    used_range(i, block_chunks(i), false);
    bit_clr(start, i);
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
