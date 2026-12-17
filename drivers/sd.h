// SD / SDHC / SDXC card driver over SPI (Pico SDK).
//
// Block API:  sd_read_blocks / sd_write_blocks  (512-byte blocks, by LBA)
// Byte API:   sd_read / sd_write  (any offset and length; partial blocks are
//             handled with read-modify-write)
//
// Usage:
//     static sd_card_t card;              // ~550 bytes, keep it static
//     sd_config_t cfg = SD_CONFIG_DEFAULT; // edit pins if needed
//     if (sd_init(&card, &cfg) != SD_OK) ...
//     sd_read_blocks(&card, 0, buf, 1);
#ifndef SD_H
#define SD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "spi_dev.h"

#ifdef __cplusplus
extern "C" {
#endif

#define SD_BLOCK_SIZE 512u

typedef enum {
    SD_OK = 0,
    SD_ERR_PARAM,           // NULL buffer, zero count, ...
    SD_ERR_NOT_INIT,        // sd_init() not called or failed
    SD_ERR_NO_CARD,         // no response to CMD0 (wiring, power, no card)
    SD_ERR_UNSUPPORTED,     // MMC or wrong-voltage card
    SD_ERR_TIMEOUT,         // card stayed busy / never finished initializing
    SD_ERR_CMD,             // card rejected a command
    SD_ERR_READ,            // no data token / error token while reading
    SD_ERR_WRITE,           // card rejected written data or reported an error
    SD_ERR_RANGE,           // access past the end of the card
} sd_err_t;

typedef enum {
    SD_TYPE_UNKNOWN = 0,
    SD_TYPE_SDSC_V1,        // SD 1.x, <= 2 GB, byte addressed
    SD_TYPE_SDSC_V2,        // SD 2.0 standard capacity, <= 2 GB, byte addressed
    SD_TYPE_SDHC,           // SDHC/SDXC, block addressed
} sd_type_t;

typedef struct {
    spi_inst_t *spi;
    uint sck, mosi, miso, cs;
    uint32_t baud_hz;       // data-transfer clock after init (init runs at 400 kHz)
} sd_config_t;

// spi0 on GP16 (MISO), GP17 (CS), GP18 (SCK), GP19 (MOSI), 12.5 MHz
#define SD_CONFIG_DEFAULT ((sd_config_t){ \
    .spi = spi0, .sck = 18, .mosi = 19, .miso = 16, .cs = 17, .baud_hz = 12500000 })

typedef struct {
    spi_dev_t bus;
    sd_type_t type;
    bool initialized;
    uint32_t block_count;   // number of 512-byte blocks (0 if CSD unreadable)
    uint32_t baud_hz;       // actual clock in use
    uint8_t scratch[SD_BLOCK_SIZE];  // used by sd_read / sd_write
} sd_card_t;

// Initialize the SPI bus and the card. Safe to call again (e.g. after a card swap).
sd_err_t sd_init(sd_card_t *card, const sd_config_t *cfg);

// Read / write `count` consecutive 512-byte blocks starting at block `lba`.
sd_err_t sd_read_blocks(sd_card_t *card, uint32_t lba, void *dst, uint32_t count);
sd_err_t sd_write_blocks(sd_card_t *card, uint32_t lba, const void *src, uint32_t count);

// Read / write `len` bytes at byte `offset`.
sd_err_t sd_read(sd_card_t *card, uint64_t offset, void *dst, size_t len);
sd_err_t sd_write(sd_card_t *card, uint64_t offset, const void *src, size_t len);

static inline uint64_t sd_capacity_bytes(const sd_card_t *card) {
    return (uint64_t)card->block_count * SD_BLOCK_SIZE;
}

const char *sd_strerror(sd_err_t err);
const char *sd_type_name(sd_type_t type);

#ifdef __cplusplus
}
#endif

#endif
