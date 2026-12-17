// FatFs disk I/O layer (diskio.h) over the SD card driver. See sd_diskio.h.

#include "sd_diskio.h"
#include "diskio.h"
#include <string.h>

static sd_card_t *disk_card;

// Buffers in picovm's virtual range (0x60000000-0x9FFFFFFF) go through this
// SRAM buffer. A page fault in the middle of a card transfer would make the
// VM start its own card command inside ours; copying to or from the buffer
// between transfers is safe.
#define BOUNCE_BLOCKS 4
static uint8_t bounce[BOUNCE_BLOCKS * SD_BLOCK_SIZE] __attribute__((aligned(4)));

static inline bool in_vm(const void *p) {
    uintptr_t a = (uintptr_t)p;
    return a >= 0x60000000u && a < 0xA0000000u;
}

static DRESULT result(sd_err_t e) {
    return e == SD_OK ? RES_OK : e == SD_ERR_RANGE || e == SD_ERR_PARAM ? RES_PARERR : RES_ERROR;
}

void fs_posix_reset(void);      // fs_posix.c

// Used only if the program hasn't mounted the card itself
static FATFS auto_fs;

void sd_diskio_attach(sd_card_t *card) {
    disk_card = card;
    // Also links in fs_posix.c (the C library's file calls on FatFs), whose
    // definitions replace the SDK's weak placeholders
    fs_posix_reset();
}

FRESULT sd_diskio_automount(void) {
    if (!disk_card)
        return FR_NOT_READY;
    return f_mount(&auto_fs, "", 1);
}

DSTATUS disk_status(BYTE pdrv) {
    if (pdrv != 0)
        return STA_NOINIT | STA_NODISK;
    return (disk_card && disk_card->initialized) ? 0 : STA_NOINIT;
}

// The card is initialized by the application (sd_init), not here
DSTATUS disk_initialize(BYTE pdrv) {
    return disk_status(pdrv);
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    if (disk_status(pdrv))
        return RES_NOTRDY;
    if (!in_vm(buff))
        return result(sd_read_blocks(disk_card, (uint32_t)sector, buff, count));
    while (count) {
        UINT n = count < BOUNCE_BLOCKS ? count : BOUNCE_BLOCKS;
        sd_err_t e = sd_read_blocks(disk_card, (uint32_t)sector, bounce, n);
        if (e != SD_OK)
            return result(e);
        memcpy(buff, bounce, n * SD_BLOCK_SIZE);   // may fault: fine here
        buff += n * SD_BLOCK_SIZE;
        sector += n;
        count -= n;
    }
    return RES_OK;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
    if (disk_status(pdrv))
        return RES_NOTRDY;
    if (!in_vm(buff))
        return result(sd_write_blocks(disk_card, (uint32_t)sector, buff, count));
    while (count) {
        UINT n = count < BOUNCE_BLOCKS ? count : BOUNCE_BLOCKS;
        memcpy(bounce, buff, n * SD_BLOCK_SIZE);   // may fault: fine here
        sd_err_t e = sd_write_blocks(disk_card, (uint32_t)sector, bounce, n);
        if (e != SD_OK)
            return result(e);
        buff += n * SD_BLOCK_SIZE;
        sector += n;
        count -= n;
    }
    return RES_OK;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    if (disk_status(pdrv))
        return RES_NOTRDY;
    switch (cmd) {
    case CTRL_SYNC:
        // sd_write_blocks returns once the card has accepted the data
        return RES_OK;
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = disk_card->block_count;
        return disk_card->block_count ? RES_OK : RES_ERROR;
    case GET_SECTOR_SIZE:
        *(WORD *)buff = SD_BLOCK_SIZE;
        return RES_OK;
    case GET_BLOCK_SIZE:
        // Erase block in sectors, used by f_mkfs to align the data area.
        // 4 MB is the usual allocation unit of SDHC cards (SD Formatter
        // aligns to it too); SDSC cards use smaller units.
        *(DWORD *)buff = disk_card->type == SD_TYPE_SDHC ? 8192 : 128;
        return RES_OK;
    default:
        return RES_PARERR;
    }
}

const char *fs_strerror(FRESULT res) {
    static const char *const names[] = {
        "OK", "disk error", "internal error", "drive not ready", "no file",
        "no path", "invalid name", "denied", "exists", "invalid object",
        "write protected", "invalid drive", "not enabled",
        "no filesystem (card not formatted, or overwritten by the VM)",
        "mkfs aborted", "timeout", "locked", "not enough core", "too many open files",
        "invalid parameter",
    };
    return (unsigned)res < sizeof names / sizeof names[0] ? names[res] : "unknown";
}
