// FatFs on the SD card: mount, list, then file tests in a scratch folder.
// Flash with `make flash FW=fs_test`, then `make monitor`.
//
// The tests write only inside /picovm_test (removed afterwards) and leave
// /picovm.txt so you can check the card on a PC. If the card has no
// filesystem, the test offers to format it, which erases the whole card:
// it only does so after you type F.
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "sd_diskio.h"

#define DIR_T     "/picovm_test"
#define BIG_FILE  DIR_T "/big.bin"
#define BIG_KB    1024
#define CHUNK     4096

static sd_card_t card;
static FATFS fs;
static FIL f;
static uint8_t buf[CHUNK];
static unsigned failures;

static bool ok(FRESULT r, const char *what) {
    if (r != FR_OK) {
        printf("  FAIL: %s: %s (%d)\n", what, fs_strerror(r), (int)r);
        failures++;
    }
    return r == FR_OK;
}

static void check(bool cond, const char *what) {
    if (!cond) {
        printf("  FAIL: %s\n", what);
        failures++;
    }
}

__attribute__((noreturn)) static void halt(void) {
    printf("\n[halted]\n");
    stdio_flush();
    while (true)
        sleep_ms(1000);
}

// Pattern byte at a file offset, so misplaced data is caught
static inline uint8_t pat(uint32_t off) {
    return (uint8_t)((off * 2654435761u) >> 24);
}

static void format_card(void) {
    printf("\nThis card has no filesystem. Type F to format it (ERASES THE WHOLE\n"
           "CARD), anything else to stop.\n");
    stdio_flush();
    int c;
    do c = getchar_timeout_us(60 * 1000000);
    while (c == '\r' || c == '\n');
    if (c != 'F')
        halt();

    static uint8_t work[16384];
    printf("Formatting (FAT32 up to 32 GB, exFAT above)...\n");
    stdio_flush();
    absolute_time_t t0 = get_absolute_time();
    if (!ok(f_mkfs("", NULL, work, sizeof work), "f_mkfs"))
        halt();
    printf("  done in %llu ms\n", absolute_time_diff_us(t0, get_absolute_time()) / 1000);
    ok(f_setlabel("PICOVM"), "f_setlabel");
}

static void show_volume(void) {
    static const char *const types[] = { "?", "FAT12", "FAT16", "FAT32", "exFAT" };
    char label[24];
    DWORD serial, free_clusters;
    FATFS *pfs;
    f_getlabel("", label, &serial);
    ok(f_getfree("", &free_clusters, &pfs), "f_getfree");
    uint64_t cluster = (uint64_t)fs.csize * 512;
    printf("Volume \"%s\", %s, cluster %lu KB, %llu MB total, %llu MB free\n",
           label, fs.fs_type <= 4 ? types[fs.fs_type] : "?", (unsigned long)(cluster / 1024),
           (uint64_t)(fs.n_fatent - 2) * cluster >> 20, (uint64_t)free_clusters * cluster >> 20);

    DIR d;
    FILINFO fi;
    printf("Root directory:\n");
    if (!ok(f_opendir(&d, "/"), "f_opendir"))
        return;
    unsigned n = 0;
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (n++ < 30)
            printf("  %s %10lu  %s\n", (fi.fattrib & AM_DIR) ? "<DIR>" : "     ",
                   (unsigned long)fi.fsize, fi.fname);
    }
    if (n > 30)
        printf("  ... %u entries in all\n", n);
    if (n == 0)
        printf("  (empty)\n");
    f_closedir(&d);
}

// Text: f_printf, then f_gets, long file name
static void test_text(void) {
    printf("\n-- text file with a long name --\n");
    const char *name = DIR_T "/A long file name, with spaces.txt";
    if (!ok(f_open(&f, name, FA_WRITE | FA_CREATE_ALWAYS), "open for write"))
        return;
    for (int i = 0; i < 100; i++)
        f_printf(&f, "line %d of the picovm FatFs test\n", i);
    ok(f_close(&f), "close");

    if (!ok(f_open(&f, name, FA_READ), "open for read"))
        return;
    char line[64], expect[64];
    int lines = 0;
    while (f_gets(line, sizeof line, &f)) {
        snprintf(expect, sizeof expect, "line %d of the picovm FatFs test\n", lines);
        check(strcmp(line, expect) == 0, "line contents");
        lines++;
    }
    check(lines == 100, "line count");
    f_close(&f);
    printf("  100 lines written and read back\n");
}

// 1 MB written and read in 4 KB chunks, with timing
static void test_big(void) {
    printf("\n-- %u KB file, %u-byte writes and reads --\n", BIG_KB, CHUNK);
    if (!ok(f_open(&f, BIG_FILE, FA_WRITE | FA_CREATE_ALWAYS), "open for write"))
        return;
    absolute_time_t t0 = get_absolute_time();
    for (uint32_t off = 0; off < BIG_KB * 1024u; off += CHUNK) {
        for (uint32_t i = 0; i < CHUNK; i++)
            buf[i] = pat(off + i);
        UINT bw;
        if (!ok(f_write(&f, buf, CHUNK, &bw), "f_write") || bw != CHUNK)
            break;
    }
    ok(f_close(&f), "close");
    uint64_t wus = absolute_time_diff_us(t0, get_absolute_time());

    if (!ok(f_open(&f, BIG_FILE, FA_READ), "open for read"))
        return;
    check(f_size(&f) == BIG_KB * 1024u, "file size");
    t0 = get_absolute_time();
    unsigned bad = 0;
    for (uint32_t off = 0; off < BIG_KB * 1024u; off += CHUNK) {
        UINT br;
        if (!ok(f_read(&f, buf, CHUNK, &br), "f_read") || br != CHUNK)
            break;
        for (uint32_t i = 0; i < CHUNK; i++)
            bad += buf[i] != pat(off + i);
    }
    uint64_t rus = absolute_time_diff_us(t0, get_absolute_time());
    check(bad == 0, "big file contents");
    printf("  write %llu ms (%llu KB/s), read %llu ms (%llu KB/s), %u bad bytes\n",
           wus / 1000, BIG_KB * 1000000ull / wus, rus / 1000, BIG_KB * 1000000ull / rus, bad);

    // Random seeks and short unaligned reads
    unsigned seeks = 0;
    uint32_t rng = 7;
    bad = 0;
    for (int k = 0; k < 200; k++) {
        rng = rng * 1664525u + 1013904223u;
        uint32_t off = (rng >> 8) % (BIG_KB * 1024u - 100);
        UINT br;
        if (!ok(f_lseek(&f, off), "f_lseek") || !ok(f_read(&f, buf, 100, &br), "f_read"))
            break;
        for (int i = 0; i < 100; i++)
            bad += buf[i] != pat(off + i);
        seeks++;
    }
    check(bad == 0, "seek reads");
    printf("  %u random seeks + 100-byte reads, %u bad bytes\n", seeks, bad);
    f_close(&f);
}

// f_expand: a contiguous preallocated file, as the VM's swap file will be
static void test_expand(void) {
    printf("\n-- contiguous 4 MB file (f_expand) --\n");
    const char *name = DIR_T "/contig.bin";
    if (!ok(f_open(&f, name, FA_WRITE | FA_CREATE_ALWAYS), "open"))
        return;
    if (ok(f_expand(&f, 4u << 20, 1), "f_expand")) {
        check(f_size(&f) == 4u << 20, "expanded size");
        // first sector of the file, from the first cluster
        LBA_t first = fs.database + (LBA_t)fs.csize * (f.obj.sclust - 2);
        printf("  starts at card block %lu, %lu blocks long\n", (unsigned long)first,
               (unsigned long)(f_size(&f) / 512));
        // write the last block through FatFs, read it raw from the card
        memset(buf, 0, 512);
        memcpy(buf, "picovm contiguous", 18);
        UINT bw;
        ok(f_lseek(&f, (4u << 20) - 512), "seek to end");
        ok(f_write(&f, buf, 512, &bw), "write last block");
        ok(f_sync(&f), "f_sync");
        static uint8_t raw[512];
        check(sd_read_blocks(&card, (uint32_t)first + (4u << 20) / 512 - 1, raw, 1) == SD_OK
              && memcmp(raw, buf, 512) == 0, "raw read of the file's last block");
        printf("  last block read raw at start + 8191: %s\n",
               memcmp(raw, buf, 512) ? "MISMATCH" : "matches");
    }
    f_close(&f);
}

static void test_cleanup(void) {
    printf("\n-- rename, delete --\n");
    ok(f_rename(BIG_FILE, DIR_T "/renamed.bin"), "f_rename");
    FILINFO fi;
    check(f_stat(BIG_FILE, &fi) == FR_NO_FILE, "old name gone");
    check(f_stat(DIR_T "/renamed.bin", &fi) == FR_OK && fi.fsize == BIG_KB * 1024u, "new name");

    DIR d;
    if (ok(f_opendir(&d, DIR_T), "opendir")) {
        char path[300];
        while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
            snprintf(path, sizeof path, DIR_T "/%s", fi.fname);
            ok(f_unlink(path), "unlink file");
        }
        f_closedir(&d);
    }
    ok(f_unlink(DIR_T), "unlink folder");
    check(f_stat(DIR_T, &fi) == FR_NO_FILE, "folder gone");
    printf("  test folder removed\n");

    // A file to look at on a PC
    if (ok(f_open(&f, "/picovm.txt", FA_WRITE | FA_CREATE_ALWAYS), "open picovm.txt")) {
        f_printf(&f, "Written by the picovm FatFs test on a Raspberry Pi Pico 2.\n");
        ok(f_close(&f), "close picovm.txt");
    }
}

int main(void) {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);
    printf("\n== fs_test ==\n");

    sd_config_t cfg = SD_CONFIG_DEFAULT;
    sd_err_t serr = sd_init(&card, &cfg);
    if (serr != SD_OK) {
        printf("sd_init failed: %s\n", sd_strerror(serr));
        halt();
    }
    printf("Card: %s, %lu MB\n", sd_type_name(card.type),
           (unsigned long)(sd_capacity_bytes(&card) >> 20));
    sd_diskio_attach(&card);

    FRESULT r = f_mount(&fs, "", 1);
    if (r == FR_NO_FILESYSTEM) {
        format_card();
        r = f_mount(&fs, "", 1);
    }
    if (!ok(r, "f_mount"))
        halt();
    show_volume();

    FILINFO fi;
    if (f_stat(DIR_T, &fi) == FR_OK)
        printf("\n(" DIR_T " left over from an earlier run; reusing it)\n");
    else
        ok(f_mkdir(DIR_T), "f_mkdir");

    absolute_time_t t0 = get_absolute_time();
    test_text();
    test_big();
    test_expand();
    test_cleanup();
    f_unmount("");

    printf("\n%s: %u failures, %llu ms\n", failures ? "FAIL" : "PASS", failures,
           absolute_time_diff_us(t0, get_absolute_time()) / 1000);
    halt();
}
