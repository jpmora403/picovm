// Thin, blocking SPI device wrapper for the Pico SDK.
//
// One spi_dev_t describes one device on an SPI bus: which peripheral it uses,
// its pins, and a software-controlled chip select. Chip select is driven as a
// plain GPIO (not the peripheral's hardware CS, which toggles between bytes).
// Mode 0 (CPOL=0, CPHA=0), 8-bit, MSB first.
#ifndef SPI_DEV_H
#define SPI_DEV_H

#include <stddef.h>
#include <stdint.h>
#include "hardware/spi.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    spi_inst_t *spi;   // spi0 or spi1
    uint sck;
    uint mosi;         // SPI TX
    uint miso;         // SPI RX
    uint cs;           // any GPIO
} spi_dev_t;

// Configure the peripheral and pins and leave CS deasserted (high).
// Returns the baud rate actually achieved.
uint32_t spi_dev_init(spi_dev_t *dev, uint32_t baud_hz);

// Change the clock rate. Returns the baud rate actually achieved.
uint32_t spi_dev_set_baud(spi_dev_t *dev, uint32_t baud_hz);

// Assert CS (low).
void spi_dev_select(spi_dev_t *dev);

// Deassert CS (high) and clock one extra byte so the device releases MISO.
void spi_dev_deselect(spi_dev_t *dev);

// Full-duplex single byte.
uint8_t spi_dev_transfer(spi_dev_t *dev, uint8_t out);

// Send len bytes, discarding what comes back.
void spi_dev_write(spi_dev_t *dev, const uint8_t *src, size_t len);

// Receive len bytes while sending `fill` (usually 0xFF).
void spi_dev_read(spi_dev_t *dev, uint8_t *dst, size_t len, uint8_t fill);

// Clock nbytes of 0xFF with CS high (e.g. SD card power-up clocks).
void spi_dev_idle_clocks(spi_dev_t *dev, size_t nbytes);

#ifdef __cplusplus
}
#endif

#endif
