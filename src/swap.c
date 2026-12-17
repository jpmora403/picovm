// The VM's backing store: a contiguous swap file on the card's FAT/exFAT
// filesystem (ChaN's FatFs). FatFs is used only here, to find or create the
// file; paging then reads and writes its blocks directly with the SD driver,
// so the fault handler never calls FatFs.

#include "swap.h"
#include "sd_diskio.h"

// Our mount, used only if the program hasn't mounted the card itself.
// Stays mounted, so the program can use f_open etc. without f_mount.
static FATFS vm_fs;

// Is the open file one unbroken run of clusters? Uses FatFs' cluster map:
// a contiguous file needs a single fragment (4 table entries).
static FRESULT is_contiguous(FIL *f, bool *contig) {
    DWORD tbl[4] = { 4 };
    f->cltbl = tbl;
    FRESULT r = f_lseek(f, CREATE_LINKMAP);
    f->cltbl = NULL;
    *contig = r == FR_OK;              // FR_NOT_ENOUGH_CORE: more than one fragment
    return r == FR_NOT_ENOUGH_CORE ? FR_OK : r;
}

static vm_err_t fs_err(FRESULT r) {
    return r == FR_NO_FILESYSTEM ? VM_ERR_NO_FS : VM_ERR_FS;
}

vm_err_t swap_open(sd_card_t *card, uint32_t *first_block) {
    sd_diskio_attach(card);

    FIL f;
    FRESULT r = f_open(&f, VM_SWAP_FILE, FA_READ | FA_WRITE | FA_OPEN_ALWAYS);
    if (r == FR_NOT_ENABLED) {
        // Not mounted yet: mount it ourselves (1 = now, to report errors here)
        r = f_mount(&vm_fs, "", 1);
        if (r != FR_OK)
            return fs_err(r);
        r = f_open(&f, VM_SWAP_FILE, FA_READ | FA_WRITE | FA_OPEN_ALWAYS);
    }
    if (r != FR_OK)
        return fs_err(r);

    // Keep the file if it's already the right size and contiguous (no writes
    // at all); otherwise empty it and allocate it again in one piece
    bool contig = false;
    if (f_size(&f) == (FSIZE_t)VM_SIZE)
        r = is_contiguous(&f, &contig);
    if (r == FR_OK && !contig) {
        r = f_lseek(&f, 0);
        if (r == FR_OK)
            r = f_truncate(&f);
        if (r == FR_OK) {
            // Marks clusters as used in the FAT; writes no data. FR_DENIED:
            // no free run of VM_SIZE on the card.
            r = f_expand(&f, VM_SIZE, 1);
            if (r == FR_DENIED) {
                f_close(&f);
                return VM_ERR_SWAP;
            }
        }
    }
    if (r != FR_OK) {
        f_close(&f);
        return fs_err(r);
    }

    FATFS *fs = f.obj.fs;
    *first_block = (uint32_t)(fs->database + (LBA_t)fs->csize * (f.obj.sclust - 2));
    r = f_close(&f);
    return r == FR_OK ? VM_OK : fs_err(r);
}
