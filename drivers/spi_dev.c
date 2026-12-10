#include "spi_dev.h"
#include "hardware/gpio.h"

uint32_t spi_dev_init(spi_dev_t *dev, uint32_t baud_hz) {
    uint32_t actual = spi_init(dev->spi, baud_hz);
    spi_set_format(dev->spi, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);

    gpio_set_function(dev->sck, GPIO_FUNC_SPI);
    gpio_set_function(dev->mosi, GPIO_FUNC_SPI);
    gpio_set_function(dev->miso, GPIO_FUNC_SPI);
    gpio_pull_up(dev->miso);   // MISO floats when no device drives it

    gpio_init(dev->cs);
    gpio_put(dev->cs, 1);
    gpio_set_dir(dev->cs, GPIO_OUT);
    return actual;
}

uint32_t spi_dev_set_baud(spi_dev_t *dev, uint32_t baud_hz) {
    return spi_set_baudrate(dev->spi, baud_hz);
}

void spi_dev_select(spi_dev_t *dev) {
    gpio_put(dev->cs, 0);
}

void spi_dev_deselect(spi_dev_t *dev) {
    gpio_put(dev->cs, 1);
    spi_dev_transfer(dev, 0xFF);
}

uint8_t spi_dev_transfer(spi_dev_t *dev, uint8_t out) {
    uint8_t in;
    spi_write_read_blocking(dev->spi, &out, &in, 1);
    return in;
}

void spi_dev_write(spi_dev_t *dev, const uint8_t *src, size_t len) {
    spi_write_blocking(dev->spi, src, len);
}

void spi_dev_read(spi_dev_t *dev, uint8_t *dst, size_t len, uint8_t fill) {
    spi_read_blocking(dev->spi, fill, dst, len);
}

void spi_dev_idle_clocks(spi_dev_t *dev, size_t nbytes) {
    gpio_put(dev->cs, 1);
    while (nbytes--)
        spi_dev_transfer(dev, 0xFF);
}
