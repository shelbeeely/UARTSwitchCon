/*
 * ESPClaw - tool/tool_x4_display.c
 * Lets the LLM show a short status message on the Xteink X4's e-paper
 * display. Included directly by tool_registry.c (not a standalone TU),
 * same as tool_gpio.c. All actual work happens in hal/hal_epd_x4.c.
 */
#include "hal/hal_epd_x4.h"
#include "util/json_util.h"
#include <stdio.h>
#include <string.h>

#define X4_BANNER_X      0
#define X4_BANNER_Y      0
#define X4_BANNER_W      800
#define X4_BANNER_H      200
#define X4_BANNER_SCALE  3
#define X4_MAX_LINES     6
#define X4_LINE_BUF_LEN  64

static bool tool_x4_show_text(const char *input_json, char *result_buf, size_t result_sz)
__attribute__((unused));
static bool tool_x4_clear_display(const char *input_json, char *result_buf, size_t result_sz)
__attribute__((unused));

/* Splits `text` on '\n' into up to X4_MAX_LINES lines, each capped to
 * X4_LINE_BUF_LEN-1 chars (hal_epd_x4_show_text truncates further to
 * whatever fits the banner width at the configured scale). */
static bool tool_x4_show_text(const char *input_json, char *result_buf, size_t result_sz)
{
    char text[512] = {0};
    if (!json_get_str(input_json, "text", text, sizeof(text)) || text[0] == '\0') {
        snprintf(result_buf, result_sz, "Error: missing 'text'");
        return false;
    }

    static char line_bufs[X4_MAX_LINES][X4_LINE_BUF_LEN];
    const char *lines[X4_MAX_LINES];
    int line_count = 0;

    const char *p = text;
    while (*p && line_count < X4_MAX_LINES) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= X4_LINE_BUF_LEN) len = X4_LINE_BUF_LEN - 1;
        memcpy(line_bufs[line_count], p, len);
        line_bufs[line_count][len] = '\0';
        lines[line_count] = line_bufs[line_count];
        line_count++;
        p = nl ? nl + 1 : p + strlen(p);
    }

    esp_err_t err = hal_epd_x4_init();
    if (err != ESP_OK) {
        snprintf(result_buf, result_sz, "Error: display init failed (%s)", esp_err_to_name(err));
        return false;
    }

    err = hal_epd_x4_show_text(X4_BANNER_X, X4_BANNER_Y, X4_BANNER_W, X4_BANNER_H,
                               X4_BANNER_SCALE, lines, line_count);
    if (err != ESP_OK) {
        snprintf(result_buf, result_sz, "Error: display update failed (%s)", esp_err_to_name(err));
        return false;
    }

    snprintf(result_buf, result_sz, "Shown on display (%d line%s).", line_count,
             line_count == 1 ? "" : "s");
    return true;
}

static bool tool_x4_clear_display(const char *input_json, char *result_buf, size_t result_sz)
{
    (void)input_json;
    esp_err_t err = hal_epd_x4_init();
    if (err == ESP_OK) err = hal_epd_x4_clear();
    if (err != ESP_OK) {
        snprintf(result_buf, result_sz, "Error: display clear failed (%s)", esp_err_to_name(err));
        return false;
    }
    snprintf(result_buf, result_sz, "Display cleared.");
    return true;
}
