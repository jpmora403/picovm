// FatFs (ChaN, third_party/fatfs) on the SD card driver.
//
// Usage:
//     static sd_card_t card;
//     static FATFS fs;
//     sd_init(&card, &cfg);
//     sd_diskio_attach(&card);
//     f_mount(&fs, "", 1);            // then f_open, f_read, f_write, ...
//
// The C library's file functions (fopen, fread, open, stat, ...) also work on
// the card once it's attached, mounting it if needed (fs_posix.c).
//
// The whole card is FatFs drive 0. With picovm, vm_init does both steps (it
// attaches the card and mounts it if you haven't), and buffers may be in
// virtual memory: they're copied through SRAM around each card transfer.
#ifndef SD_DISKIO_H
#define SD_DISKIO_H

#include "sd.h"
#include "ff.h"

#ifdef __cplusplus
extern "C" {
#endif

// Give FatFs the card to use (already initialized with sd_init). Closes any
// files still open through fopen/open.
void sd_diskio_attach(sd_card_t *card);

// Mount the attached card on an internal FATFS (stays mounted). Used when a
// file call finds nothing mounted; f_mount your own FATFS to replace it.
FRESULT sd_diskio_automount(void);

// Text for a FatFs result code
const char *fs_strerror(FRESULT res);

#ifdef __cplusplus
}
#endif

#endif
