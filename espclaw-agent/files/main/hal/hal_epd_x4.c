/*
 * ESPClaw - hal/hal_epd_x4.c
 * See hal_epd_x4.h. SSD1677 command sequence ported from GxEPD2's
 * GxEPD2_426_GDEQ0426T82 (BSD-licensed, https://github.com/ZinggJM/GxEPD2) -
 * same commands/timing, re-expressed over native ESP-IDF SPI with manually
 * driven CS (kept low across multi-byte RAM-write bursts, matching what the
 * controller expects; SPI-master hardware CS is intentionally not used here
 * since it would toggle between chunked transfers).
 *
 * Pins (confirmed against both a working community sample - github.com/
 * CidVonHighwind/xteink-x4-sample - and a reverse-engineered schematic -
 * github.com/sunwoods/Xteink-X4): SCLK=8, MOSI=10, CS=21, DC=4, RST=5,
 * BUSY=6. These are hardwired on the X4 board, not user-configurable.
 */
#include "hal_epd_x4.h"
#include "font5x7.h"
#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdlib.h>
#include <string.h>

static const char *TAG = "hal_epd_x4";

#define PIN_SCLK  8
#define PIN_MOSI  10
#define PIN_CS    21
#define PIN_DC    4
#define PIN_RST   5
#define PIN_BUSY  6

#define SPI_HOST_USED   SPI2_HOST
#define SPI_CLOCK_HZ    (40 * 1000 * 1000)  /* validated at 40MHz by xteink-x4-sample */
#define SPI_CHUNK_BYTES 2048

#define BUSY_TIMEOUT_MS 10000

static spi_device_handle_t s_spi = NULL;
static bool s_bus_ready = false;
static bool s_panel_ready = false;

/* ---- low level: GPIO/SPI primitives, mirroring GxEPD2_EPD's private helpers ---- */

static void epd_cs(bool low) { gpio_set_level(PIN_CS, low ? 0 : 1); }
static void epd_dc(bool data) { gpio_set_level(PIN_DC, data ? 1 : 0); }

static void epd_spi_raw(const uint8_t *buf, size_t len)
{
    spi_transaction_t t = { .length = len * 8, .tx_buffer = buf };
    spi_device_polling_transmit(s_spi, &t);
}

static void epd_write_command(uint8_t cmd)
{
    epd_dc(false);
    epd_cs(true);
    epd_spi_raw(&cmd, 1);
    epd_cs(false);
    epd_dc(true);
}

static void epd_write_data_byte(uint8_t d)
{
    epd_cs(true);
    epd_spi_raw(&d, 1);
    epd_cs(false);
}

static void epd_write_data_buf(const uint8_t *data, size_t n)
{
    epd_cs(true);
    size_t off = 0;
    while (off < n) {
        size_t chunk = (n - off) > SPI_CHUNK_BYTES ? SPI_CHUNK_BYTES : (n - off);
        epd_spi_raw(data + off, chunk);
        off += chunk;
    }
    epd_cs(false);
}

/* Fill `count` bytes of `value` into RAM, all under one CS-low session
 * (used for full-screen clear, where allocating a 48000-byte buffer isn't
 * worth it - a small repeating chunk does the same job). */
static void epd_write_fill(uint8_t value, size_t count)
{
    uint8_t chunk[SPI_CHUNK_BYTES];
    memset(chunk, value, sizeof(chunk));
    epd_cs(true);
    size_t off = 0;
    while (off < count) {
        size_t n = (count - off) > sizeof(chunk) ? sizeof(chunk) : (count - off);
        epd_spi_raw(chunk, n);
        off += n;
    }
    epd_cs(false);
}

static void epd_reset(void)
{
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    gpio_set_level(PIN_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(10));
}

static void epd_wait_busy(void)
{
    vTaskDelay(pdMS_TO_TICKS(1));
    TickType_t start = xTaskGetTickCount();
    while (gpio_get_level(PIN_BUSY) == 1) {  /* busy_level = HIGH for this panel */
        if ((xTaskGetTickCount() - start) > pdMS_TO_TICKS(BUSY_TIMEOUT_MS)) {
            ESP_LOGW(TAG, "busy timeout");
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

/* ---- panel command sequences, ported 1:1 from GxEPD2_426_GDEQ0426T82 ---- */

static void epd_set_partial_ram_area(uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    y = EPD_X4_HEIGHT - y - h;  /* gates reversed on this panel */
    epd_write_command(0x11);
    epd_write_data_byte(0x01);  /* x increase, y decrease */
    epd_write_command(0x44);
    epd_write_data_byte(x % 256);
    epd_write_data_byte(x / 256);
    epd_write_data_byte((x + w - 1) % 256);
    epd_write_data_byte((x + w - 1) / 256);
    epd_write_command(0x45);
    epd_write_data_byte((y + h - 1) % 256);
    epd_write_data_byte((y + h - 1) / 256);
    epd_write_data_byte(y % 256);
    epd_write_data_byte(y / 256);
    epd_write_command(0x4e);
    epd_write_data_byte(x % 256);
    epd_write_data_byte(x / 256);
    epd_write_command(0x4f);
    epd_write_data_byte((y + h - 1) % 256);
    epd_write_data_byte((y + h - 1) / 256);
}

static void epd_init_display(void)
{
    epd_reset();
    vTaskDelay(pdMS_TO_TICKS(10));
    epd_write_command(0x12);  /* SWRESET */
    vTaskDelay(pdMS_TO_TICKS(10));
    epd_write_command(0x18);
    epd_write_data_byte(0x80);
    epd_write_command(0x0C);
    epd_write_data_byte(0xAE);
    epd_write_data_byte(0xC7);
    epd_write_data_byte(0xC3);
    epd_write_data_byte(0xC0);
    epd_write_data_byte(0x80);
    epd_write_command(0x01);  /* driver output control */
    epd_write_data_byte((EPD_X4_HEIGHT - 1) % 256);
    epd_write_data_byte((EPD_X4_HEIGHT - 1) / 256);
    epd_write_data_byte(0x02);
    epd_write_command(0x3C);  /* border waveform */
    epd_write_data_byte(0x01);
    epd_set_partial_ram_area(0, 0, EPD_X4_WIDTH, EPD_X4_HEIGHT);
    s_panel_ready = true;
}

static void epd_update_full(void)
{
    epd_write_command(0x21);
    epd_write_data_byte(0x40);
    epd_write_data_byte(0x00);
    epd_write_command(0x1A);  /* fast full update */
    epd_write_data_byte(0x5A);
    epd_write_command(0x22);
    epd_write_data_byte(0xd7);
    epd_write_command(0x20);
    epd_wait_busy();
}

static void epd_update_part(void)
{
    epd_write_command(0x21);
    epd_write_data_byte(0x00);
    epd_write_data_byte(0x00);
    epd_write_command(0x22);
    epd_write_data_byte(0xfc);
    epd_write_command(0x20);
    epd_wait_busy();
}

/* ---- public API ---- */

esp_err_t hal_epd_x4_init(void)
{
    if (s_bus_ready) return ESP_OK;

    gpio_config_t out_conf = {
        .pin_bit_mask = (1ULL << PIN_CS) | (1ULL << PIN_DC) | (1ULL << PIN_RST),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t err = gpio_config(&out_conf);
    if (err != ESP_OK) return err;
    gpio_set_level(PIN_CS, 1);
    gpio_set_level(PIN_DC, 1);
    gpio_set_level(PIN_RST, 1);

    gpio_config_t in_conf = {
        .pin_bit_mask = (1ULL << PIN_BUSY),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    err = gpio_config(&in_conf);
    if (err != ESP_OK) return err;

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = PIN_MOSI,
        .miso_io_num = -1,
        .sclk_io_num = PIN_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SPI_CHUNK_BYTES,
    };
    err = spi_bus_initialize(SPI_HOST_USED, &bus_cfg, SPI_DMA_CH_AUTO);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(err));
        return err;
    }

    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = SPI_CLOCK_HZ,
        .mode = 0,
        .spics_io_num = -1,  /* CS driven manually, see header comment */
        .queue_size = 1,
    };
    err = spi_bus_add_device(SPI_HOST_USED, &dev_cfg, &s_spi);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_add_device failed: %s", esp_err_to_name(err));
        return err;
    }

    s_bus_ready = true;
    ESP_LOGI(TAG, "e-paper SPI ready (SCLK=%d MOSI=%d CS=%d DC=%d RST=%d BUSY=%d)",
             PIN_SCLK, PIN_MOSI, PIN_CS, PIN_DC, PIN_RST, PIN_BUSY);
    return ESP_OK;
}

esp_err_t hal_epd_x4_clear(void)
{
    if (!s_bus_ready) return ESP_ERR_INVALID_STATE;
    if (!s_panel_ready) epd_init_display();

    size_t n = (size_t)EPD_X4_WIDTH * EPD_X4_HEIGHT / 8;

    epd_set_partial_ram_area(0, 0, EPD_X4_WIDTH, EPD_X4_HEIGHT);
    epd_write_command(0x26);  /* previous buffer */
    epd_write_fill(0xFF, n);

    epd_set_partial_ram_area(0, 0, EPD_X4_WIDTH, EPD_X4_HEIGHT);
    epd_write_command(0x24);  /* current buffer */
    epd_write_fill(0xFF, n);

    epd_update_full();
    return ESP_OK;
}

/* Sets/clears one pixel in a local 1bpp row-major buffer (1=white, 0=black,
 * matching the panel's own RAM convention). */
static void fb_set_pixel(uint8_t *fb, int16_t wb, int16_t x, int16_t y, bool black)
{
    if (!black) return;  /* buffer starts all-white; only need to clear bits */
    fb[y * wb + (x / 8)] &= (uint8_t)~(0x80 >> (x % 8));
}

static void fb_draw_char(uint8_t *fb, int16_t wb, int16_t h, int16_t x, int16_t y,
                         unsigned char ch, uint8_t scale)
{
    const unsigned char *glyph = &font5x7[(size_t)ch * 5];
    for (int col = 0; col < 5; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < 7; row++) {
            if (!((bits >> row) & 1)) continue;
            for (int sy = 0; sy < scale; sy++) {
                int py = y + row * scale + sy;
                if (py < 0 || py >= h) continue;
                for (int sx = 0; sx < scale; sx++) {
                    int px = x + col * scale + sx;
                    if (px < 0 || px >= wb * 8) continue;
                    fb_set_pixel(fb, wb, px, py, true);
                }
            }
        }
    }
}

esp_err_t hal_epd_x4_show_text(int16_t x, int16_t y, int16_t w, int16_t h,
                               uint8_t scale, const char *const *lines, int line_count)
{
    if (!s_bus_ready) return ESP_ERR_INVALID_STATE;
    if ((w % 8) != 0) return ESP_ERR_INVALID_ARG;
    if (x < 0 || y < 0 || x + w > EPD_X4_WIDTH || y + h > EPD_X4_HEIGHT) return ESP_ERR_INVALID_ARG;
    if (scale < 1) scale = 1;

    if (!s_panel_ready) epd_init_display();

    int16_t wb = w / 8;
    size_t fb_size = (size_t)wb * h;
    uint8_t *fb = malloc(fb_size);
    if (!fb) return ESP_ERR_NO_MEM;
    memset(fb, 0xFF, fb_size);  /* white background */

    int cell_w = 6 * scale;   /* 5 font columns + 1 spacing column */
    int cell_h = 8 * scale;   /* 7 font rows + 1 spacing row */
    int max_cols = w / cell_w;

    for (int li = 0; li < line_count; li++) {
        int line_y = li * cell_h;
        if (line_y + cell_h > h) break;
        const char *s = lines[li];
        if (!s) continue;
        int col = 0;
        for (const char *p = s; *p && col < max_cols; p++, col++) {
            unsigned char ch = (unsigned char)*p;
            if (ch > 0xFF) ch = '?';
            fb_draw_char(fb, wb, h, col * cell_w, line_y, ch, scale);
        }
    }

    epd_set_partial_ram_area(x, y, w, h);
    epd_write_command(0x24);  /* current buffer */
    epd_write_data_buf(fb, fb_size);

    epd_set_partial_ram_area(x, y, w, h);
    epd_write_command(0x26);  /* previous buffer, keep diff-buffer in sync */
    epd_write_data_buf(fb, fb_size);

    free(fb);

    epd_set_partial_ram_area(x, y, w, h);
    epd_update_part();
    return ESP_OK;
}
