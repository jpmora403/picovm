#include "sd.h"

#include <string.h>
#include "pico/time.h"

// ---- Protocol constants ----
#define CMD0    0    // GO_IDLE_STATE
#define CMD8    8    // SEND_IF_COND
#define CMD9    9    // SEND_CSD
#define CMD12   12   // STOP_TRANSMISSION
#define CMD13   13   // SEND_STATUS
#define CMD16   16   // SET_BLOCKLEN
#define CMD17   17   // READ_SINGLE_BLOCK
#define CMD18   18   // READ_MULTIPLE_BLOCK
#define CMD24   24   // WRITE_BLOCK
#define CMD25   25   // WRITE_MULTIPLE_BLOCK
#define CMD55   55   // APP_CMD
#define CMD58   58   // READ_OCR
#define ACMD    0x80 // flag: prefix with CMD55
#define ACMD23  (ACMD | 23)  // SET_WR_BLK_ERASE_COUNT
#define ACMD41  (ACMD | 41)  // SD_SEND_OP_COND

#define R1_READY            0x00
#define R1_IDLE             0x01
#define R1_ILLEGAL_COMMAND  0x04
#define R1_NO_RESPONSE      0xFF

#define TOKEN_START_BLOCK   0xFE  // single read/write, multi read
#define TOKEN_START_MULTI   0xFC  // multi write
#define TOKEN_STOP_TRAN     0xFD  // end multi write
#define DATA_RESP_MASK      0x1F
#define DATA_RESP_ACCEPTED  0x05

// ---- Timeouts (ms) ----
#define INIT_TIMEOUT_MS   3000
#define READY_TIMEOUT_MS  500
#define READ_TIMEOUT_MS   200
#define WRITE_TIMEOUT_MS  500

#define INIT_BAUD_HZ      400000

// ---- Low-level helpers ----

// Wait until the card stops signalling busy (MISO held low).
static bool wait_ready(sd_card_t *c, uint32_t timeout_ms) {
    absolute_time_t deadline = make_timeout_time_ms(timeout_ms);
    do {
        if (spi_dev_transfer(&c->bus, 0xFF) == 0xFF)
            return true;
    } while (!time_reached(deadline));
    return false;
}

// Send a command and return its R1 response. Leaves the card selected:
// the caller reads any extra response/data and then calls spi_dev_deselect().
static uint8_t sd_cmd(sd_card_t *c, uint8_t cmd, uint32_t arg) {
    if (cmd & ACMD) {
        cmd &= 0x7F;
        uint8_t r1 = sd_cmd(c, CMD55, 0);
        if (r1 > R1_IDLE)
            return r1;
    }

    if (cmd != CMD12) {   // CMD12 is sent mid-transfer, card already selected
        spi_dev_deselect(&c->bus);
        spi_dev_select(&c->bus);
        if (cmd != CMD0 && !wait_ready(c, READY_TIMEOUT_MS))
            return R1_NO_RESPONSE;
    }

    uint8_t crc = 0x01;                 // CRC is ignored in SPI mode except for:
    if (cmd == CMD0) crc = 0x95;
    if (cmd == CMD8) crc = 0x87;

    uint8_t frame[6] = {
        (uint8_t)(0x40 | cmd),
        (uint8_t)(arg >> 24), (uint8_t)(arg >> 16), (uint8_t)(arg >> 8), (uint8_t)arg,
        crc,
    };
    spi_dev_write(&c->bus, frame, sizeof frame);

    if (cmd == CMD12)
        spi_dev_transfer(&c->bus, 0xFF);  // discard stuff byte

    for (int i = 0; i < 10; i++) {
        uint8_t r1 = spi_dev_transfer(&c->bus, 0xFF);
        if (!(r1 & 0x80))
            return r1;
    }
    return R1_NO_RESPONSE;
}

// Receive one data block (after a read command or during a multi-block read).
static bool read_data(sd_card_t *c, uint8_t *dst, size_t len) {
    absolute_time_t deadline = make_timeout_time_ms(READ_TIMEOUT_MS);
    uint8_t token;
    do {
        token = spi_dev_transfer(&c->bus, 0xFF);
    } while (token == 0xFF && !time_reached(deadline));
    if (token != TOKEN_START_BLOCK)
        return false;   // timeout or error token

    spi_dev_read(&c->bus, dst, len, 0xFF);
    spi_dev_transfer(&c->bus, 0xFF);   // CRC (unchecked)
    spi_dev_transfer(&c->bus, 0xFF);
    return true;
}

// Send one 512-byte data block with the given start token.
static bool write_data(sd_card_t *c, uint8_t token, const uint8_t *src) {
    if (!wait_ready(c, WRITE_TIMEOUT_MS))
        return false;
    spi_dev_transfer(&c->bus, token);
    spi_dev_write(&c->bus, src, SD_BLOCK_SIZE);
    spi_dev_transfer(&c->bus, 0xFF);   // dummy CRC
    spi_dev_transfer(&c->bus, 0xFF);
    uint8_t resp = spi_dev_transfer(&c->bus, 0xFF);
    return (resp & DATA_RESP_MASK) == DATA_RESP_ACCEPTED;
}

// CMD13: true if the card reports no errors (R2 == 0x0000).
static bool status_ok(sd_card_t *c) {
    uint8_t r1 = sd_cmd(c, CMD13, 0);
    uint8_t r2 = spi_dev_transfer(&c->bus, 0xFF);
    spi_dev_deselect(&c->bus);
    return r1 == R1_READY && r2 == 0;
}

static uint32_t card_addr(const sd_card_t *c, uint32_t lba) {
    return c->type == SD_TYPE_SDHC ? lba : lba * SD_BLOCK_SIZE;
}

static uint32_t csd_block_count(const uint8_t csd[16]) {
    uint64_t blocks;
    switch (csd[0] >> 6) {
    case 0: {   // CSD v1 (SDSC)
        uint32_t read_bl_len = csd[5] & 0x0F;
        uint32_t c_size = ((uint32_t)(csd[6] & 0x03) << 10) | ((uint32_t)csd[7] << 2) | (csd[8] >> 6);
        uint32_t c_size_mult = ((csd[9] & 0x03) << 1) | (csd[10] >> 7);
        blocks = (uint64_t)(c_size + 1) << (c_size_mult + 2 + read_bl_len - 9);
        break;
    }
    case 1: {   // CSD v2 (SDHC/SDXC)
        uint32_t c_size = ((uint32_t)(csd[7] & 0x3F) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
        blocks = (uint64_t)(c_size + 1) * 1024;
        break;
    }
    default:
        return 0;
    }
    return blocks > UINT32_MAX ? UINT32_MAX : (uint32_t)blocks;
}

static sd_err_t check_access(const sd_card_t *c, uint32_t lba, const void *buf, uint32_t count) {
    if (!c->initialized)
        return SD_ERR_NOT_INIT;
    if (!buf || count == 0)
        return SD_ERR_PARAM;
    if (c->block_count && (uint64_t)lba + count > c->block_count)
        return SD_ERR_RANGE;
    return SD_OK;
}

// ---- Public API ----

sd_err_t sd_init(sd_card_t *card, const sd_config_t *cfg) {
    if (!card || !cfg)
        return SD_ERR_PARAM;

    memset(card, 0, sizeof *card);
    card->bus = (spi_dev_t){ cfg->spi, cfg->sck, cfg->mosi, cfg->miso, cfg->cs };
    spi_dev_init(&card->bus, INIT_BAUD_HZ);

    sleep_ms(10);                            // card power-up
    spi_dev_idle_clocks(&card->bus, 10);     // >= 74 clocks with CS high

    // Reset into SPI mode
    uint8_t r1 = R1_NO_RESPONSE;
    for (int i = 0; i < 10 && r1 != R1_IDLE; i++)
        r1 = sd_cmd(card, CMD0, 0);
    spi_dev_deselect(&card->bus);
    if (r1 != R1_IDLE)
        return SD_ERR_NO_CARD;

    // Check version / voltage range
    bool v2;
    uint8_t buf[4];
    r1 = sd_cmd(card, CMD8, 0x1AA);
    if (r1 == R1_IDLE) {
        spi_dev_read(&card->bus, buf, 4, 0xFF);
        spi_dev_deselect(&card->bus);
        if ((buf[2] & 0x0F) != 0x01 || buf[3] != 0xAA)
            return SD_ERR_UNSUPPORTED;
        v2 = true;
    } else if (r1 & R1_ILLEGAL_COMMAND) {
        spi_dev_deselect(&card->bus);
        v2 = false;
    } else {
        spi_dev_deselect(&card->bus);
        return SD_ERR_CMD;
    }

    // Start initialization; tell v2 cards we support high capacity
    absolute_time_t deadline = make_timeout_time_ms(INIT_TIMEOUT_MS);
    do {
        r1 = sd_cmd(card, ACMD41, v2 ? (1u << 30) : 0);
        spi_dev_deselect(&card->bus);
    } while (r1 == R1_IDLE && !time_reached(deadline));
    if (r1 == R1_IDLE)
        return SD_ERR_TIMEOUT;
    if (r1 != R1_READY)
        return v2 ? SD_ERR_CMD : SD_ERR_UNSUPPORTED;   // v1 rejecting ACMD41: MMC

    // Determine addressing mode
    if (v2) {
        r1 = sd_cmd(card, CMD58, 0);
        spi_dev_read(&card->bus, buf, 4, 0xFF);
        spi_dev_deselect(&card->bus);
        if (r1 != R1_READY)
            return SD_ERR_CMD;
        card->type = (buf[0] & 0x40) ? SD_TYPE_SDHC : SD_TYPE_SDSC_V2;
    } else {
        card->type = SD_TYPE_SDSC_V1;
    }

    if (card->type != SD_TYPE_SDHC) {
        r1 = sd_cmd(card, CMD16, SD_BLOCK_SIZE);
        spi_dev_deselect(&card->bus);
        if (r1 != R1_READY)
            return SD_ERR_CMD;
    }

    card->baud_hz = spi_dev_set_baud(&card->bus, cfg->baud_hz);

    // Capacity from CSD
    uint8_t csd[16];
    r1 = sd_cmd(card, CMD9, 0);
    if (r1 == R1_READY && read_data(card, csd, sizeof csd))
        card->block_count = csd_block_count(csd);
    spi_dev_deselect(&card->bus);

    card->initialized = true;
    return SD_OK;
}

sd_err_t sd_read_blocks(sd_card_t *card, uint32_t lba, void *dst, uint32_t count) {
    sd_err_t err = check_access(card, lba, dst, count);
    if (err)
        return err;

    uint8_t *p = dst;
    uint32_t addr = card_addr(card, lba);

    if (count == 1) {
        if (sd_cmd(card, CMD17, addr) != R1_READY) {
            spi_dev_deselect(&card->bus);
            return SD_ERR_CMD;
        }
        bool ok = read_data(card, p, SD_BLOCK_SIZE);
        spi_dev_deselect(&card->bus);
        return ok ? SD_OK : SD_ERR_READ;
    }

    if (sd_cmd(card, CMD18, addr) != R1_READY) {
        spi_dev_deselect(&card->bus);
        return SD_ERR_CMD;
    }
    err = SD_OK;
    for (uint32_t i = 0; i < count; i++, p += SD_BLOCK_SIZE) {
        if (!read_data(card, p, SD_BLOCK_SIZE)) {
            err = SD_ERR_READ;
            break;
        }
    }
    sd_cmd(card, CMD12, 0);
    wait_ready(card, READY_TIMEOUT_MS);
    spi_dev_deselect(&card->bus);
    return err;
}

sd_err_t sd_write_blocks(sd_card_t *card, uint32_t lba, const void *src, uint32_t count) {
    sd_err_t err = check_access(card, lba, src, count);
    if (err)
        return err;

    const uint8_t *p = src;
    uint32_t addr = card_addr(card, lba);

    if (count == 1) {
        if (sd_cmd(card, CMD24, addr) != R1_READY) {
            spi_dev_deselect(&card->bus);
            return SD_ERR_CMD;
        }
        bool ok = write_data(card, TOKEN_START_BLOCK, p);
        bool done = wait_ready(card, WRITE_TIMEOUT_MS);
        spi_dev_deselect(&card->bus);
        if (!ok)
            return SD_ERR_WRITE;
        if (!done)
            return SD_ERR_TIMEOUT;
        return status_ok(card) ? SD_OK : SD_ERR_WRITE;
    }

    // Pre-erase hint speeds up multi-block writes; failure is harmless
    sd_cmd(card, ACMD23, count);
    spi_dev_deselect(&card->bus);

    if (sd_cmd(card, CMD25, addr) != R1_READY) {
        spi_dev_deselect(&card->bus);
        return SD_ERR_CMD;
    }
    for (uint32_t i = 0; i < count; i++, p += SD_BLOCK_SIZE) {
        if (!write_data(card, TOKEN_START_MULTI, p)) {
            err = SD_ERR_WRITE;
            break;
        }
    }
    bool done = wait_ready(card, WRITE_TIMEOUT_MS);
    spi_dev_transfer(&card->bus, TOKEN_STOP_TRAN);
    spi_dev_transfer(&card->bus, 0xFF);
    done = wait_ready(card, WRITE_TIMEOUT_MS) && done;
    spi_dev_deselect(&card->bus);

    if (err)
        return err;
    if (!done)
        return SD_ERR_TIMEOUT;
    return status_ok(card) ? SD_OK : SD_ERR_WRITE;
}

sd_err_t sd_read(sd_card_t *card, uint64_t offset, void *dst, size_t len) {
    if (!dst && len)
        return SD_ERR_PARAM;
    uint8_t *p = dst;

    while (len) {
        uint32_t lba = (uint32_t)(offset / SD_BLOCK_SIZE);
        size_t in_block = offset % SD_BLOCK_SIZE;
        sd_err_t err;

        if (in_block == 0 && len >= SD_BLOCK_SIZE) {
            uint32_t n = (uint32_t)(len / SD_BLOCK_SIZE);   // whole blocks straight into dst
            if ((err = sd_read_blocks(card, lba, p, n)))
                return err;
            size_t bytes = (size_t)n * SD_BLOCK_SIZE;
            p += bytes; offset += bytes; len -= bytes;
        } else {
            if ((err = sd_read_blocks(card, lba, card->scratch, 1)))
                return err;
            size_t chunk = SD_BLOCK_SIZE - in_block;
            if (chunk > len) chunk = len;
            memcpy(p, card->scratch + in_block, chunk);
            p += chunk; offset += chunk; len -= chunk;
        }
    }
    return SD_OK;
}

sd_err_t sd_write(sd_card_t *card, uint64_t offset, const void *src, size_t len) {
    if (!src && len)
        return SD_ERR_PARAM;
    const uint8_t *p = src;

    while (len) {
        uint32_t lba = (uint32_t)(offset / SD_BLOCK_SIZE);
        size_t in_block = offset % SD_BLOCK_SIZE;
        sd_err_t err;

        if (in_block == 0 && len >= SD_BLOCK_SIZE) {
            uint32_t n = (uint32_t)(len / SD_BLOCK_SIZE);
            if ((err = sd_write_blocks(card, lba, p, n)))
                return err;
            size_t bytes = (size_t)n * SD_BLOCK_SIZE;
            p += bytes; offset += bytes; len -= bytes;
        } else {   // partial block: read-modify-write
            if ((err = sd_read_blocks(card, lba, card->scratch, 1)))
                return err;
            size_t chunk = SD_BLOCK_SIZE - in_block;
            if (chunk > len) chunk = len;
            memcpy(card->scratch + in_block, p, chunk);
            if ((err = sd_write_blocks(card, lba, card->scratch, 1)))
                return err;
            p += chunk; offset += chunk; len -= chunk;
        }
    }
    return SD_OK;
}

const char *sd_strerror(sd_err_t err) {
    switch (err) {
    case SD_OK:              return "ok";
    case SD_ERR_PARAM:       return "invalid parameter";
    case SD_ERR_NOT_INIT:    return "card not initialized";
    case SD_ERR_NO_CARD:     return "no card response (check wiring, power, card inserted)";
    case SD_ERR_UNSUPPORTED: return "unsupported card";
    case SD_ERR_TIMEOUT:     return "timeout";
    case SD_ERR_CMD:         return "command rejected";
    case SD_ERR_READ:        return "read failed";
    case SD_ERR_WRITE:       return "write failed";
    case SD_ERR_RANGE:       return "address out of range";
    }
    return "unknown error";
}

const char *sd_type_name(sd_type_t type) {
    switch (type) {
    case SD_TYPE_SDSC_V1: return "SDSC (v1)";
    case SD_TYPE_SDSC_V2: return "SDSC (v2)";
    case SD_TYPE_SDHC:    return "SDHC/SDXC";
    default:              return "unknown";
    }
}
