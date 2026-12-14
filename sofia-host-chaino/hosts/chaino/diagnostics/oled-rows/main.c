/* Chaino_Oled, RP2040-Zero. Run from SRAM via BOOTSEL. No USB, flash or VM. */
#include <string.h>
#include "pico/stdlib.h"
#include "hardware/spi.h"
#include "hardware/watchdog.h"
#include "rp_hal.h"
#if !PICO_NO_FLASH
#error This test must be built for RAM only
#endif

static void output(uint pin, bool value) {
    gpio_init(pin);
    gpio_put(pin, value);
    gpio_set_dir(pin, GPIO_OUT);
}

static void send(bool data, const uint8_t *src, size_t size) {
    gpio_put(CH_OLED_SPI_DC_PIN, data);
    gpio_put(CH_OLED_SPI_CS_PIN, 0);
    busy_wait_us_32(1);
    spi_write_blocking(spi0, src, size);
    busy_wait_us_32(1);
    gpio_put(CH_OLED_SPI_CS_PIN, 1);
}
#define CMD(...) do { const uint8_t c[] = { __VA_ARGS__ }; send(false,c,sizeof c); } while (0)

static void bars(unsigned count) {
    uint8_t row[CH_OLED_WIDTH] = {0};
    for (unsigned i = 0; i < count; i++)
        memset(row + 64 - 12 * count + 24 * i + 6, 0xff, 12);
    for (unsigned p = 0; p < CH_OLED_PAGES; p++) {
        CMD(0xb0 | p, 0x02, 0x10);
        send(true, row, sizeof row);
    }
}

int main(void) {
    output(CH_OLED_SPI_CS_PIN, 1);
    output(CH_OLED_SPI_DC_PIN, 0);
    output(CH_OLED_SPI_RST_PIN, 0);
    spi_init(spi0, 1000000);
    gpio_set_function(CH_OLED_SPI_SCK_PIN, GPIO_FUNC_SPI);
    gpio_set_function(CH_OLED_SPI_MOSI_PIN, GPIO_FUNC_SPI);
    sleep_ms(30);
    gpio_put(CH_OLED_SPI_RST_PIN, 1);
    sleep_ms(30);
    CMD(0xae,0xd5,0x80,0xa8,0x3f,0xd3,0x00,0x40,0xad,0x8b,
        0xa1,0xc8,0xda,0x12,0x81,0xcf,0xd9,0x22,0xdb,0x35,0xa4,0xa6);
    bars(0);
    CMD(0xaf);
    sleep_ms(250);
    for (unsigned cycle = 0; cycle < 3; cycle++) {
        for (unsigned n = 1; n <= 3; n++) {
            bars(n);
            sleep_ms(1600);
            bars(0);
            sleep_ms(300);
            if (n == 2) {
                uint8_t pixels[CH_OLED_WIDTH];
                memset(pixels, 0xff, sizeof pixels);
                for (unsigned p = 0; p < CH_OLED_PAGES; p++) {
                    CMD(0xb0 | p, 0x02, 0x10);
                    send(true, pixels, sizeof pixels);
                }
            } else {
                CMD(0x81, n == 1 ? 0xcf : 0x30, 0xa5);
            }
            sleep_ms(3500);
            CMD(0xa4,0x81,0xcf);
            bars(0);
            sleep_ms(900);
        }
    }
    CMD(0xae);
    watchdog_reboot(0, 0, 50);
    for (;;) tight_loop_contents();
}

