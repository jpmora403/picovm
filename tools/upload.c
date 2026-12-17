// Upload firmware: receives files over USB serial and writes them to the SD
// card through FatFs, for when the card can't go into a PC. Driven by
// scripts/upload.py (`make upload FILES="..."`).
//
// Protocol: one command per line, one reply line each ("ERR <text>" on
// failure).
//   PING                  -> PONG
//   PUT <size> <path>     -> READY; then the host sends the data in chunks
//                            of CHUNK bytes (the last one shorter), waiting
//                            for "OK" after each; finally DONE <crc32 hex>.
//                            A file that doesn't arrive whole is deleted.
//   LS [dir]              -> one line per entry: "D <name>" or "F <size> <name>", then END
//   RM <path>             -> OK
//   DF                    -> FREE <bytes free> <bytes total>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pico/stdlib.h"
#include "sd_diskio.h"

#define CHUNK       4096
#define DATA_TIMEOUT_US (5 * 1000 * 1000)

static sd_card_t card;
static FATFS fs;
static FIL fil;
static uint8_t buf[CHUNK];

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (int k = 0; k < 8; k++)
            crc = (crc >> 1) ^ (0xEDB88320u & -(crc & 1));
    }
    return ~crc;
}

static void reply(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    stdio_flush();
}

// Exactly n bytes from USB, or false after DATA_TIMEOUT_US without any
static bool read_exact(uint8_t *dst, int n) {
    while (n > 0) {
        int got = stdio_get_until((char *)dst, n, make_timeout_time_us(DATA_TIMEOUT_US));
        if (got <= 0)
            return false;
        dst += got;
        n -= got;
    }
    return true;
}

static bool read_line(char *line, int max) {
    int n = 0;
    for (;;) {
        int c = getchar_timeout_us(1000000);
        if (c == PICO_ERROR_TIMEOUT)
            continue;
        if (c == '\r')
            continue;
        if (c == '\n')
            break;
        if (n < max - 1)
            line[n++] = (char)c;
    }
    line[n] = '\0';
    return true;
}

static void cmd_put(char *args) {
    char *end;
    unsigned long size = strtoul(args, &end, 10);
    while (*end == ' ')
        end++;
    const char *path = end;
    if (end == args || !*path) {
        reply("ERR usage: PUT <size> <path>");
        return;
    }
    FRESULT r = f_open(&fil, path, FA_WRITE | FA_CREATE_ALWAYS);
    // Ask FatFs to put the file in one contiguous run (faster to mmap later).
    // No such run free: carry on, the file just ends up in pieces.
    if (r == FR_OK && size && f_expand(&fil, size, 0) == FR_DENIED)
        r = FR_OK;
    if (r != FR_OK) {
        f_close(&fil);
        reply("ERR %s: %s", path, fs_strerror(r));
        return;
    }
    reply("READY");

    uint32_t crc = 0;
    unsigned long left = size;
    while (left) {
        int n = left < CHUNK ? (int)left : CHUNK;
        if (!read_exact(buf, n)) {
            f_close(&fil);
            f_unlink(path);
            reply("ERR timed out waiting for data; %s removed", path);
            return;
        }
        UINT bw;
        r = f_write(&fil, buf, (UINT)n, &bw);
        if (r != FR_OK || bw != (UINT)n) {
            f_close(&fil);
            f_unlink(path);
            reply("ERR write: %s; %s removed", r != FR_OK ? fs_strerror(r) : "card full", path);
            return;
        }
        crc = crc32_update(crc, buf, (size_t)n);
        left -= (unsigned long)n;
        reply("OK");
    }
    r = f_close(&fil);
    if (r != FR_OK) {
        f_unlink(path);
        reply("ERR close: %s", fs_strerror(r));
        return;
    }
    reply("DONE %08lx", (unsigned long)crc);
}

static void cmd_ls(const char *dir) {
    DIR d;
    FILINFO fi;
    FRESULT r = f_opendir(&d, *dir ? dir : "/");
    if (r != FR_OK) {
        reply("ERR %s", fs_strerror(r));
        return;
    }
    while (f_readdir(&d, &fi) == FR_OK && fi.fname[0]) {
        if (fi.fattrib & AM_DIR)
            reply("D %s", fi.fname);
        else
            reply("F %llu %s", (unsigned long long)fi.fsize, fi.fname);
    }
    f_closedir(&d);
    reply("END");
}

int main(void) {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);

    sd_config_t cfg = SD_CONFIG_DEFAULT;
    sd_err_t serr = sd_init(&card, &cfg);
    FRESULT r = FR_NOT_READY;
    if (serr == SD_OK) {
        sd_diskio_attach(&card);
        r = f_mount(&fs, "", 1);
    }
    if (serr != SD_OK)
        reply("picovm upload: SD card: %s", sd_strerror(serr));
    else if (r != FR_OK)
        reply("picovm upload: %s", fs_strerror(r));
    else
        reply("picovm upload ready");

    static char line[300];
    for (;;) {
        read_line(line, sizeof line);
        if (!line[0])
            continue;
        if (serr != SD_OK || r != FR_OK) {
            reply("ERR no card or filesystem");
            continue;
        }
        if (!strcmp(line, "PING"))
            reply("PONG");
        else if (!strncmp(line, "PUT ", 4))
            cmd_put(line + 4);
        else if (!strcmp(line, "LS") || !strncmp(line, "LS ", 3))
            cmd_ls(line[2] ? line + 3 : "");
        else if (!strncmp(line, "RM ", 3)) {
            FRESULT rr = f_unlink(line + 3);
            if (rr == FR_OK)
                reply("OK");
            else
                reply("ERR %s", fs_strerror(rr));
        } else if (!strcmp(line, "DF")) {
            DWORD free_cl;
            FATFS *pfs;
            FRESULT rr = f_getfree("", &free_cl, &pfs);
            if (rr != FR_OK)
                reply("ERR %s", fs_strerror(rr));
            else
                reply("FREE %llu %llu", (unsigned long long)free_cl * pfs->csize * 512,
                      (unsigned long long)(pfs->n_fatent - 2) * pfs->csize * 512);
        } else
            reply("ERR unknown command: %s", line);
    }
}
