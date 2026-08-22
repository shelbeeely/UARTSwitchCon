/*
 * ESPClaw - hal/hal_epd_x4.h
 * Driver for the Xteink X4's 4.26" 800x480 e-paper display (SSD1677
 * controller, GDEQ0426T82 panel). Ported from the command sequence in
 * ZinggJM/GxEPD2's GxEPD2_426_GDEQ0426T82 class (same panel, community-
 * verified pin mapping cross-checked against CidVonHighwind/xteink-x4-sample
 * and a reverse-engineered schematic) onto native ESP-IDF SPI - no Arduino/
 * GxEPD2/Adafruit_GFX dependency.
 *
 * Scope is intentionally narrow: init, full-screen clear, and drawing a
 * left-aligned text banner into a bounded rectangular region via partial
 * refresh. It does not support arbitrary bitmaps, grayscale, or rotation.
 */
#ifndef HAL_EPD_X4_H
#define HAL_EPD_X4_H

#include "esp_err.h"
#include <stdint.h>

#define EPD_X4_WIDTH   800
#define EPD_X4_HEIGHT  480

/* Initialise SPI + GPIOs. Does not talk to the panel yet (lazy init on first use). */
esp_err_t hal_epd_x4_init(void);

/* Full-screen white clear + full refresh (~1.6s). Also (re)runs panel init if needed. */
esp_err_t hal_epd_x4_clear(void);

/*
 * Draw up to `max_lines` lines of text (each truncated to what fits at the
 * given scale) left-aligned starting at (x, y), inside a white-filled box
 * of size (w, h), using a partial refresh (~0.6s). w must be a multiple of
 * 8; x/y/w/h must stay within EPD_X4_WIDTH/EPD_X4_HEIGHT. `scale` is an
 * integer pixel multiplier for the built-in 5x7 font (2 or 3 is readable at
 * this panel's 220 PPI).
 */
esp_err_t hal_epd_x4_show_text(int16_t x, int16_t y, int16_t w, int16_t h,
                               uint8_t scale, const char *const *lines, int line_count);

#endif /* HAL_EPD_X4_H */
