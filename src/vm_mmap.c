// mmap/munmap/msync on picovm: map a file from the SD card into virtual
// memory, or get zeroed anonymous memory.
//
//   int fd = open("/model.bin", O_RDONLY);
//   float *w = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
//   close(fd);                       // the mapping stays valid
//   ... w[i] ...                     // pages come from the file on first touch
//   munmap(w, size);
//
// How: mmap reserves a page-aligned range in the VM heap and records where
// the file's data sits on the card (FatFs cluster map, so fragmented files
// work). When the fault handler pages in a mapped page that hasn't been
// written, it reads it from the file with the SD driver, no FatFs. A written
// page goes to the swap file like any other, so MAP_PRIVATE is copy-on-write.
//
// Supported: PROT_READ, PROT_READ | PROT_WRITE with MAP_PRIVATE,
// MAP_SHARED read-only, MAP_ANONYMOUS. offset: a multiple of PAGE_SIZE.
// Not supported: writable MAP_SHARED (changes never reach the file;
// ENOTSUP), MAP_FIXED, unmapping part of a mapping.
// The file must not be changed, truncated or deleted while it's mapped.
// A store into a mapping without PROT_WRITE calls panic_handler (where a PC
// would raise SIGSEGV).

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "vm.h"
#include "page.h"
#include "vm_mmap.h"
#include "fs_posix.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

#ifndef VM_MMAP_MAX
#define VM_MMAP_MAX 8           // mappings at once
#endif

// A run of file blocks that are consecutive on the card
typedef struct {
    uint32_t file_block;        // first 512-byte block of the file it covers
    uint32_t card_block;
    uint32_t nblocks;
} extent_t;

typedef struct {
    void     *block;            // from vm_malloc (NULL: slot free)
    uint32_t  first_vp, npages; // mapped pages
    bool      writable;
    bool      anonymous;
    uint32_t  file_block;       // offset / 512
    uint64_t  file_bytes;       // file size from the offset on (0: anonymous)
    extent_t *ext;              // SRAM, nex entries
    uint32_t  nex;
} mapping_t;

static mapping_t maps[VM_MMAP_MAX];
static sd_card_t *map_card;
unsigned mmap_readonly_count;   // mappings without PROT_WRITE (fast path)

void mmap_init(sd_card_t *card) {
    for (int i = 0; i < VM_MMAP_MAX; i++) {
        free(maps[i].ext);
        maps[i] = (mapping_t){0};
    }
    map_card = card;
    mmap_readonly_count = 0;
}

static mapping_t *find(uint32_t vp) {
    for (int i = 0; i < VM_MMAP_MAX; i++)
        if (maps[i].block && vp - maps[i].first_vp < maps[i].npages)
            return &maps[i];
    return NULL;
}

bool mmap_fill_page(uint32_t vp, uint8_t *frame) {
    mapping_t *m = find(vp);
    if (!m)
        return false;
    uint64_t t0 = time_us_64();

    // This page's part of the file
    uint64_t off = (uint64_t)(vp - m->first_vp) * PAGE_SIZE;
    uint32_t avail = off >= m->file_bytes ? 0
                   : m->file_bytes - off < PAGE_SIZE ? (uint32_t)(m->file_bytes - off) : PAGE_SIZE;
    uint32_t b = m->file_block + (uint32_t)(off / SD_BLOCK_SIZE);   // file block to read
    uint32_t left = (avail + SD_BLOCK_SIZE - 1) / SD_BLOCK_SIZE;
    uint8_t *dst = frame;

    for (uint32_t i = 0; i < m->nex && left; i++) {
        extent_t *e = &m->ext[i];
        if (b < e->file_block || b >= e->file_block + e->nblocks)
            continue;
        uint32_t n = e->file_block + e->nblocks - b;
        if (n > left)
            n = left;
        if (sd_read_blocks(map_card, e->card_block + (b - e->file_block), dst, n) != SD_OK)
            panic_handler();
        dst += n * SD_BLOCK_SIZE;
        b += n;
        left -= n;
    }
    if (left)
        panic_handler();                          // cluster map doesn't cover the file
    memset(frame + avail, 0, PAGE_SIZE - avail);  // past the end of the file

    if (avail) {
        vm_stats.page_reads++;
        vm_stats.map_reads++;
        vm_stats.sd_read_us += time_us_64() - t0;
    } else {
        vm_stats.zero_fills++;
    }
    return true;
}

bool mmap_readonly_slow(uint32_t addr, uint32_t span) {
    uint32_t first = (addr - VM_BASE) / PAGE_SIZE, last = (addr + span - 1 - VM_BASE) / PAGE_SIZE;
    for (uint32_t vp = first; vp <= last; vp++) {
        mapping_t *m = find(vp);
        if (m && !m->writable)
            return true;
    }
    return false;
}

// Card extents of the file from fil's cluster map (FatFs fast seek)
static int build_extents(FIL *fil, mapping_t *m) {
    // First call with no room: FatFs reports the table size it needs
    DWORD probe[2] = { 2, 0 };
    DWORD *tbl = probe;
    fil->cltbl = tbl;
    FRESULT r = f_lseek(fil, CREATE_LINKMAP);
    if (r == FR_NOT_ENOUGH_CORE) {
        DWORD need = probe[0];
        tbl = malloc(need * sizeof(DWORD));
        if (!tbl) {
            fil->cltbl = NULL;
            return ENOMEM;
        }
        tbl[0] = need;
        fil->cltbl = tbl;
        r = f_lseek(fil, CREATE_LINKMAP);
    }
    fil->cltbl = NULL;                            // back to normal seeking
    if (r != FR_OK) {
        if (tbl != probe) free(tbl);
        return EIO;
    }

    // tbl: [size] then (cluster count, first cluster) pairs, 0-terminated
    FATFS *fs = fil->obj.fs;
    uint32_t nfrag = 0;
    for (DWORD *p = tbl + 1; p[0]; p += 2)
        nfrag++;
    m->ext = malloc((nfrag ? nfrag : 1) * sizeof(extent_t));
    if (!m->ext) {
        if (tbl != probe) free(tbl);
        return ENOMEM;
    }
    uint32_t fb = 0;
    for (DWORD *p = tbl + 1; p[0]; p += 2) {
        uint32_t n = p[0] * fs->csize;
        m->ext[m->nex++] = (extent_t){ fb, (uint32_t)(fs->database + (LBA_t)fs->csize * (p[1] - 2)), n };
        fb += n;
    }
    if (tbl != probe) free(tbl);
    return 0;
}

static void *fail(int err) {
    errno = err;
    return MAP_FAILED;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t offset) {
    (void)addr;                                   // a hint only
    bool anon = flags & MAP_ANONYMOUS;
    int type = flags & (MAP_SHARED | MAP_PRIVATE);
    if (len == 0 || (type != MAP_SHARED && type != MAP_PRIVATE) || offset < 0
        || offset % PAGE_SIZE)
        return fail(EINVAL);
    if (flags & MAP_FIXED)
        return fail(ENOTSUP);
    if (type == MAP_SHARED && (prot & PROT_WRITE) && !anon)
        return fail(ENOTSUP);                     // changes would never reach the file
    if (len > VM_SIZE)
        return fail(ENOMEM);

    int slot = -1;
    for (int i = 0; i < VM_MMAP_MAX && slot < 0; i++)
        if (!maps[i].block)
            slot = i;
    if (slot < 0)
        return fail(ENOMEM);

    mapping_t m = { .writable = (prot & PROT_WRITE) != 0, .anonymous = anon };
    if (!anon) {
        FIL *fil = fs_posix_file(fd);
        if (!fil)
            return fail(EBADF);
        if (!(fil->flag & FA_READ))
            return fail(EACCES);
        uint64_t size = f_size(fil);
        m.file_block = (uint32_t)(offset / SD_BLOCK_SIZE);
        m.file_bytes = (uint64_t)offset < size ? size - (uint64_t)offset : 0;
        if (size) {
            int err = build_extents(fil, &m);
            if (err)
                return fail(err);
        }
    }

    // Page-aligned range: one extra page of room, so no page of the mapping
    // is shared with another heap block
    uint32_t npages = (uint32_t)((len + PAGE_SIZE - 1) / PAGE_SIZE);
    void *block = vm_malloc((size_t)npages * PAGE_SIZE + PAGE_SIZE);
    if (block && ((uintptr_t)block - VM_BASE) >= VM_SIZE) {
        vm_free(block);                            // vm_init not called: SRAM heap
        block = NULL;
    }
    if (!block) {
        free(m.ext);
        return fail(ENOMEM);
    }
    uint32_t start = ((uint32_t)(uintptr_t)block + PAGE_SIZE - 1) & ~(uint32_t)(PAGE_SIZE - 1);
    m.block = block;
    m.first_vp = (start - VM_BASE) / PAGE_SIZE;
    m.npages = npages;

    // Publish it, and drop whatever an earlier block left in these pages
    // (resident copies, swap contents), so they come from the file or as zeros
    uint32_t s = save_and_disable_interrupts();
    maps[slot] = m;
    if (!m.writable)
        mmap_readonly_count++;
    page_discard(m.first_vp, m.npages);
    restore_interrupts(s);
    return (void *)(uintptr_t)start;
}

int munmap(void *addr, size_t len) {
    (void)len;                                    // whole mappings only
    uint32_t a = (uint32_t)(uintptr_t)addr;
    if (a % PAGE_SIZE || a - VM_BASE >= VM_SIZE) {
        errno = EINVAL;
        return -1;
    }
    mapping_t *m = find((a - VM_BASE) / PAGE_SIZE);
    if (!m || m->first_vp != (a - VM_BASE) / PAGE_SIZE) {
        errno = EINVAL;
        return -1;
    }
    void *block = m->block;
    extent_t *ext = m->ext;
    uint32_t s = save_and_disable_interrupts();
    if (!m->writable)
        mmap_readonly_count--;
    *m = (mapping_t){0};
    restore_interrupts(s);
    free(ext);
    vm_free(block);                               // drops its pages, no write-back
    return 0;
}

// Nothing to write back: private and read-only mappings never write the file
int msync(void *addr, size_t len, int flags) {
    (void)addr;
    (void)len;
    (void)flags;
    return 0;
}
