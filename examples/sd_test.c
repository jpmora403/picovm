// SD card smoke test. Flash with `make flash FW=sd_test`, then `make monitor`.
//
// Reads card info and block 0, then (on 'w') writes a test pattern to a few
// blocks in the middle of the card, reads it back, and restores the original
// data. Don't pull power during the write test.
#include <stdio.h>
#include <string.h>
#include "pico/stdlib.h"
#include "sd.h"

#define TEST_BLOCKS  4
#define SPEED_KB     256

static sd_card_t card;
static uint8_t orig[TEST_BLOCKS * SD_BLOCK_SIZE];
static uint8_t pattern[TEST_BLOCKS * SD_BLOCK_SIZE];
static uint8_t readback[TEST_BLOCKS * SD_BLOCK_SIZE];

static bool check(sd_err_t err, const char *what) {
    if (err)
        printf("  %s: FAILED (%s)\n", what, sd_strerror(err));
    return err == SD_OK;
}

static void write_test(void) {
    uint32_t lba = card.block_count ? card.block_count / 2 : 2048;
    printf("Write test on blocks %lu-%lu\n", (unsigned long)lba, (unsigned long)(lba + TEST_BLOCKS - 1));

    if (!check(sd_read_blocks(&card, lba, orig, TEST_BLOCKS), "save original"))
        return;

    for (size_t i = 0; i < sizeof pattern; i++)
        pattern[i] = (uint8_t)(i * 7 + 13);

    bool ok = check(sd_write_blocks(&card, lba, pattern, TEST_BLOCKS), "write pattern")
           && check(sd_read_blocks(&card, lba, readback, TEST_BLOCKS), "read back");
    if (ok)
        printf("  multi-block verify: %s\n", memcmp(pattern, readback, sizeof pattern) ? "MISMATCH" : "ok");

    // Byte-level API: unaligned write spanning a block boundary
    const char msg[] = "hello from picovm";
    char got[sizeof msg] = {0};
    uint64_t off = (uint64_t)lba * SD_BLOCK_SIZE + SD_BLOCK_SIZE - 5;
    if (check(sd_write(&card, off, msg, sizeof msg), "unaligned write")
        && check(sd_read(&card, off, got, sizeof got), "unaligned read"))
        printf("  unaligned verify: %s\n", memcmp(msg, got, sizeof msg) ? "MISMATCH" : "ok");

    if (check(sd_write_blocks(&card, lba, orig, TEST_BLOCKS), "restore original"))
        printf("  original data restored\n");
}

static void speed_test(void) {
    uint32_t blocks = SPEED_KB * 1024 / SD_BLOCK_SIZE;
    absolute_time_t t0 = get_absolute_time();
    for (uint32_t i = 0; i < blocks; i += TEST_BLOCKS)
        if (!check(sd_read_blocks(&card, i, readback, TEST_BLOCKS), "speed read"))
            return;
    int64_t us = absolute_time_diff_us(t0, get_absolute_time());
    printf("Read speed: %u KB in %lld ms (%lld KB/s)\n", SPEED_KB, us / 1000, (int64_t)SPEED_KB * 1000000 / us);
}

static void run(void) {
    sd_config_t cfg = SD_CONFIG_DEFAULT;
    printf("\n== SD card test ==\n");
    printf("Pins: SCK=GP%u MOSI=GP%u MISO=GP%u CS=GP%u\n", cfg.sck, cfg.mosi, cfg.miso, cfg.cs);

    sd_err_t err = sd_init(&card, &cfg);
    if (err) {
        printf("Init failed: %s\n", sd_strerror(err));
        return;
    }
    printf("Card: %s, %lu blocks (%llu MB), SPI %lu Hz\n", sd_type_name(card.type),
           (unsigned long)card.block_count,
           (unsigned long long)(sd_capacity_bytes(&card) >> 20), (unsigned long)card.baud_hz);

    uint8_t *b0 = readback;
    if (check(sd_read_blocks(&card, 0, b0, 1), "read block 0"))
        printf("Block 0 signature: %02X %02X %s\n", b0[510], b0[511],
               (b0[510] == 0x55 && b0[511] == 0xAA) ? "(valid MBR/boot sector)" : "");

    speed_test();

    printf("Press 'w' for the write test, any other key to skip\n");
    if (getchar() == 'w')
        write_test();
}

int main(void) {
    stdio_init_all();
    while (!stdio_usb_connected())
        sleep_ms(100);
    sleep_ms(100);

    for (;;) {
        run();
        printf("Press any key to run again\n");
        getchar();
    }
}
