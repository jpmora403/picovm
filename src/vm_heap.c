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
#include "page.h"   // page_discard, PAGE_SIZE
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
// Allocator core: two regions, each a pair of chunk bitmaps
//
// The virtual range is split in two, so the bookkeeping stays small even for
// a large V_MEM:
//
//   small region  [0, SMALL_REGION)        VM_HEAP_CHUNK-byte chunks (64)
//                 allocations up to VM_HEAP_SMALL_MAX bytes (1 KB)
//   large region  [SMALL_REGION, VM_SIZE)  VM_HEAP_LARGE_CHUNK-byte chunks (4 KB)
//                 everything bigger
//
// If its preferred region is full, an allocation tries the other one.
//
// Within a region, two bitmaps in SRAM describe the chunks:
//   used[]   bit set = chunk belongs to an allocated block
//   start[]  bit set = chunk is the first chunk of an allocated block
// A block is its start chunk plus the used chunks after it, up to the next
// start bit or free chunk. Freeing just clears bits, so free neighbours merge
// automatically. Allocation is next-fit: search from where the last block
// ended, then wrap around once.
//
// SRAM cost: 2 bits per chunk.
//   V_MEM 16 MB: small 8 MB (32 KB) + large 8 MB (512 B)   = ~33 KB
//   V_MEM 1 GB:  small 8 MB (32 KB) + large 1016 MB (62 KB) = ~94 KB
// ---------------------------------------------------------------------------

#ifndef VM_HEAP_CHUNK               // small-region chunk
#define VM_HEAP_CHUNK 64u
#endif
#ifndef VM_HEAP_LARGE_CHUNK         // large-region chunk
#define VM_HEAP_LARGE_CHUNK 4096u
#endif
#ifndef VM_HEAP_SMALL_MAX           // largest allocation sent to the small region
#define VM_HEAP_SMALL_MAX 1024u
#endif
#ifndef VM_HEAP_SMALL_REGION        // size of the small region
#if V_MEM <= (16u << 20)
#define VM_HEAP_SMALL_REGION (V_MEM / 2)
#else
#define VM_HEAP_SMALL_REGION (8u << 20)
#endif
#endif

#if (VM_HEAP_CHUNK < 8) || (VM_HEAP_CHUNK & (VM_HEAP_CHUNK - 1))
#error "VM_HEAP_CHUNK must be a power of two, at least 8 (malloc alignment)"
#endif
#if (VM_HEAP_LARGE_CHUNK < VM_HEAP_CHUNK) || (VM_HEAP_LARGE_CHUNK & (VM_HEAP_LARGE_CHUNK - 1))
#error "VM_HEAP_LARGE_CHUNK must be a power of two, at least VM_HEAP_CHUNK"
#endif
#if (VM_HEAP_SMALL_REGION % VM_HEAP_LARGE_CHUNK) || VM_HEAP_SMALL_REGION >= V_MEM
#error "VM_HEAP_SMALL_REGION must be a multiple of VM_HEAP_LARGE_CHUNK and less than V_MEM"
#endif

#define SMALL_CHUNKS ((uint32_t)VM_HEAP_SMALL_REGION / VM_HEAP_CHUNK)
#define LARGE_CHUNKS ((uint32_t)(V_MEM - VM_HEAP_SMALL_REGION) / VM_HEAP_LARGE_CHUNK)
#define WORDS(n)     (((n) + 31) / 32)

typedef struct {
    uint32_t  offset;    // start of the region, from VM_BASE
    uint32_t  chunk;     // chunk size in bytes
    uint32_t  nchunks;
    uint32_t *used;
    uint32_t *start;
    uint32_t  rover;     // chunk where the next search begins
} heap_region_t;

static uint32_t small_used[WORDS(SMALL_CHUNKS)], small_start[WORDS(SMALL_CHUNKS)];
static uint32_t large_used[WORDS(LARGE_CHUNKS)], large_start[WORDS(LARGE_CHUNKS)];

static heap_region_t small_region = {
    0, VM_HEAP_CHUNK, SMALL_CHUNKS, small_used, small_start, 0 };
static heap_region_t large_region = {
    VM_HEAP_SMALL_REGION, VM_HEAP_LARGE_CHUNK, LARGE_CHUNKS, large_used, large_start, 0 };

static inline bool bit(const uint32_t *map, uint32_t i) { return map[i >> 5] & (1u << (i & 31)); }
static inline void bit_set(uint32_t *map, uint32_t i)   { map[i >> 5] |= 1u << (i & 31); }
static inline void bit_clr(uint32_t *map, uint32_t i)   { map[i >> 5] &= ~(1u << (i & 31)); }

// Set or clear bits [i, i + n) of r->used, a whole word at a time where possible
static void used_range(heap_region_t *r, uint32_t i, uint32_t n, bool value) {
    uint32_t end = i + n;
    while (i < end) {
        if ((i & 31) == 0 && end - i >= 32) {
            r->used[i >> 5] = value ? 0xFFFFFFFFu : 0;
            i += 32;
        } else {
            if (value) bit_set(r->used, i); else bit_clr(r->used, i);
            i++;
        }
    }
}

// First run of n free chunks starting in [from, to), or -1. Skips whole
// words that are all used or all free.
static int32_t find_free_run(const heap_region_t *r, uint32_t n, uint32_t from, uint32_t to) {
    uint32_t run = 0, run_start = from;
    uint32_t i = from;
    while (i < to) {
        if ((i & 31) == 0 && to - i >= 32) {
            uint32_t w = r->used[i >> 5];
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
        if (bit(r->used, i)) {
            run = 0;
        } else {
            if (run == 0) run_start = i;
            if (++run >= n) return (int32_t)run_start;
        }
        i++;
    }
    return -1;
}

// Allocate size bytes from r (caller holds the lock). NULL if it doesn't fit.
static void *region_alloc(heap_region_t *r, size_t size) {
    if (size > (size_t)r->nchunks * r->chunk)
        return NULL;
    uint32_t n = (uint32_t)((size + r->chunk - 1) / r->chunk);

    int32_t found = find_free_run(r, n, r->rover, r->nchunks);
    if (found < 0)
        found = find_free_run(r, n, 0, r->nchunks);   // wrap around
    if (found < 0)
        return NULL;

    uint32_t i = (uint32_t)found;
    used_range(r, i, n, true);
    bit_set(r->start, i);
    r->rover = (i + n < r->nchunks) ? i + n : 0;
    return (void *)(uintptr_t)(VM_BASE + r->offset + i * r->chunk);
}

// Region holding p (which must be inside the virtual range)
static inline heap_region_t *region_of(const void *p) {
    uint32_t off = (uint32_t)((uintptr_t)p - VM_BASE);
    return off < VM_HEAP_SMALL_REGION ? &small_region : &large_region;
}

// Chunk index of p within r, which must be the start of an allocated block.
// Anything else (a pointer into the middle of a block, a double free) is a
// bug in the caller: panic rather than corrupt the heap.
static uint32_t block_index(const heap_region_t *r, const void *p) {
    uint32_t off = (uint32_t)((uintptr_t)p - VM_BASE) - r->offset;
    uint32_t i = off / r->chunk;
    if (off % r->chunk || !bit(r->start, i) || !bit(r->used, i))
        panic_handler();
    return i;
}

// Length in chunks of the block starting at chunk i
static uint32_t block_chunks(const heap_region_t *r, uint32_t i) {
    uint32_t j = i + 1;
    while (j < r->nchunks) {
        if ((j & 31) == 0 && r->nchunks - j >= 32
            && r->used[j >> 5] == 0xFFFFFFFFu && r->start[j >> 5] == 0) {
            j += 32;                           // whole word inside this block
            continue;
        }
        if (!bit(r->used, j) || bit(r->start, j))
            break;
        j++;
    }
    return j - i;
}

void vm_heap_init(void) {
    uint32_t s = heap_lock();
    memset(small_used, 0, sizeof small_used);   // SRAM only: fine under the lock
    memset(small_start, 0, sizeof small_start);
    memset(large_used, 0, sizeof large_used);
    memset(large_start, 0, sizeof large_start);
    small_region.rover = 0;
    large_region.rover = 0;
    heap_ready = true;
    heap_unlock(s);
}

void *vm_malloc(size_t size) {
    if (!heap_ready)
        return malloc(size);           // before vm_init: normal SRAM heap
    if (size == 0 || size > VM_SIZE)
        return NULL;                   // C allows NULL for size 0

    bool small = size <= VM_HEAP_SMALL_MAX;
    uint32_t s = heap_lock();
    void *p = region_alloc(small ? &small_region : &large_region, size);
    if (p == NULL)                     // preferred region full: try the other
        p = region_alloc(small ? &large_region : &small_region, size);
    heap_unlock(s);
    return p;
}

// Usable size of a block returned by vm_malloc (needed by vm_realloc)
static size_t vm_block_size(const void *p) {
    heap_region_t *r = region_of(p);
    uint32_t s = heap_lock();
    size_t n = (size_t)block_chunks(r, block_index(r, p)) * r->chunk;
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

    heap_region_t *r = region_of(p);
    uint32_t s = heap_lock();
    uint32_t i = block_index(r, p);
    uint32_t n = block_chunks(r, i);
    used_range(r, i, n, false);
    bit_clr(r->start, i);

    // Drop the pages that lay entirely inside the block, so they're neither
    // written back nor read again. Pages it only partly covered may hold
    // other blocks' data, so they stay.
    uint32_t off   = r->offset + i * r->chunk;          // block start, from VM_BASE
    uint32_t first = (off + PAGE_SIZE - 1) / PAGE_SIZE; // first whole page
    uint32_t end   = (off + n * r->chunk) / PAGE_SIZE;  // past the last whole page
    if (end > first)
        page_discard(first, end - first);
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
