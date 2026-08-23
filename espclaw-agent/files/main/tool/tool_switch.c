/*
 * ESPClaw - tool/tool_switch.c
 * Lets the LLM press buttons on a Nintendo Switch via UARTSwitchCon.
 * Included directly by tool_registry.c (not a standalone TU), same as
 * tool_gpio.c. All actual work happens in hal/hal_espnow_switch.c.
 */
#include "hal/hal_espnow_switch.h"
#include "util/json_util.h"
#include "config.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>
#include <strings.h>

static bool tool_switch_press_button(const char *input_json, char *result_buf, size_t result_sz)
__attribute__((unused));
static bool tool_switch_move_dpad(const char *input_json, char *result_buf, size_t result_sz)
__attribute__((unused));
static bool tool_switch_move_stick(const char *input_json, char *result_buf, size_t result_sz)
__attribute__((unused));
static bool tool_switch_link_status(const char *input_json, char *result_buf, size_t result_sz)
__attribute__((unused));

static int switch_clamp_hold_ms(int hold_ms)
{
    if (hold_ms <= 0) hold_ms = CONFIG_ESPCLAW_SWITCH_TAP_MS;
    if (hold_ms > CONFIG_ESPCLAW_SWITCH_MAX_HOLD_MS) hold_ms = CONFIG_ESPCLAW_SWITCH_MAX_HOLD_MS;
    return hold_ms;
}

static int switch_button_mask(const char *name)
{
    if (strcasecmp(name, "A") == 0) return SWITCH_BTN_A;
    if (strcasecmp(name, "B") == 0) return SWITCH_BTN_B;
    if (strcasecmp(name, "X") == 0) return SWITCH_BTN_X;
    if (strcasecmp(name, "Y") == 0) return SWITCH_BTN_Y;
    if (strcasecmp(name, "L") == 0) return SWITCH_BTN_L;
    if (strcasecmp(name, "R") == 0) return SWITCH_BTN_R;
    if (strcasecmp(name, "ZL") == 0) return SWITCH_BTN_ZL;
    if (strcasecmp(name, "ZR") == 0) return SWITCH_BTN_ZR;
    if (strcasecmp(name, "MINUS") == 0 || strcasecmp(name, "-") == 0) return SWITCH_BTN_MINUS;
    if (strcasecmp(name, "PLUS") == 0 || strcasecmp(name, "+") == 0) return SWITCH_BTN_PLUS;
    if (strcasecmp(name, "LCLICK") == 0) return SWITCH_BTN_LCLICK;
    if (strcasecmp(name, "RCLICK") == 0) return SWITCH_BTN_RCLICK;
    if (strcasecmp(name, "HOME") == 0) return SWITCH_BTN_HOME;
    if (strcasecmp(name, "CAPTURE") == 0) return SWITCH_BTN_CAPTURE;
    if (strcasecmp(name, "SL") == 0) return SWITCH_BTN_SL;
    if (strcasecmp(name, "SR") == 0) return SWITCH_BTN_SR;
    return -1;
}

static int switch_dpad_value(const char *name)
{
    if (strcasecmp(name, "up") == 0) return SWITCH_DPAD_U;
    if (strcasecmp(name, "down") == 0) return SWITCH_DPAD_D;
    if (strcasecmp(name, "left") == 0) return SWITCH_DPAD_L;
    if (strcasecmp(name, "right") == 0) return SWITCH_DPAD_R;
    if (strcasecmp(name, "up_left") == 0) return SWITCH_DPAD_UL;
    if (strcasecmp(name, "up_right") == 0) return SWITCH_DPAD_UR;
    if (strcasecmp(name, "down_left") == 0) return SWITCH_DPAD_DL;
    if (strcasecmp(name, "down_right") == 0) return SWITCH_DPAD_DR;
    if (strcasecmp(name, "center") == 0) return SWITCH_DPAD_CENTER;
    return -1;
}

/* Tap: press, hold for hold_ms, release. Blocks for the hold duration. */
static bool tool_switch_press_button(const char *input_json, char *result_buf, size_t result_sz)
{
    char button[16] = {0};
    int hold_ms = 0;
    if (!json_get_str(input_json, "button", button, sizeof(button))) {
        snprintf(result_buf, result_sz, "Error: missing 'button'");
        return false;
    }
    json_get_int(input_json, "hold_ms", &hold_ms);
    hold_ms = switch_clamp_hold_ms(hold_ms);

    int mask = switch_button_mask(button);
    if (mask < 0) {
        snprintf(result_buf, result_sz,
                 "Error: unknown button '%s' (try A/B/X/Y/L/R/ZL/ZR/MINUS/PLUS/"
                 "LCLICK/RCLICK/HOME/CAPTURE/SL/SR)", button);
        return false;
    }

    if (hal_espnow_switch_set_buttons((uint16_t)mask, true) != ESP_OK) {
        snprintf(result_buf, result_sz, "Error: ESP-NOW link not configured (set ESPCLAW_SWITCH_ESPNOW_PEER_MAC via menuconfig)");
        return false;
    }
    vTaskDelay(pdMS_TO_TICKS(hold_ms));
    hal_espnow_switch_set_buttons((uint16_t)mask, false);

    snprintf(result_buf, result_sz, "Pressed %s for %dms", button, hold_ms);
    return true;
}

/* Tap the dpad in a direction, hold, then return to center. */
static bool tool_switch_move_dpad(const char *input_json, char *result_buf, size_t result_sz)
{
    char direction[16] = {0};
    int hold_ms = 0;
    if (!json_get_str(input_json, "direction", direction, sizeof(direction))) {
        snprintf(result_buf, result_sz, "Error: missing 'direction'");
        return false;
    }
    json_get_int(input_json, "hold_ms", &hold_ms);
    hold_ms = switch_clamp_hold_ms(hold_ms);

    int dpad = switch_dpad_value(direction);
    if (dpad < 0) {
        snprintf(result_buf, result_sz,
                 "Error: unknown direction '%s' (try up/down/left/right/"
                 "up_left/up_right/down_left/down_right/center)", direction);
        return false;
    }

    if (hal_espnow_switch_set_dpad((uint8_t)dpad) != ESP_OK) {
        snprintf(result_buf, result_sz, "Error: ESP-NOW link not configured (set ESPCLAW_SWITCH_ESPNOW_PEER_MAC via menuconfig)");
        return false;
    }
    if (dpad != SWITCH_DPAD_CENTER) {
        vTaskDelay(pdMS_TO_TICKS(hold_ms));
        hal_espnow_switch_set_dpad(SWITCH_DPAD_CENTER);
    }

    snprintf(result_buf, result_sz, "D-pad %s for %dms", direction, hold_ms);
    return true;
}

/* Push the left stick toward (x, y), hold, then re-center.
 * x/y are -100..100 (0=center), matching how an LLM naturally reasons
 * about direction/intensity rather than raw 0-255 stick bytes. */
static bool tool_switch_move_stick(const char *input_json, char *result_buf, size_t result_sz)
{
    int x = 0, y = 0, hold_ms = 0;
    if (!json_get_int(input_json, "x", &x) || !json_get_int(input_json, "y", &y)) {
        snprintf(result_buf, result_sz, "Error: missing 'x' or 'y' (-100..100)");
        return false;
    }
    json_get_int(input_json, "hold_ms", &hold_ms);
    hold_ms = switch_clamp_hold_ms(hold_ms);

    if (x < -100) x = -100; if (x > 100) x = 100;
    if (y < -100) y = -100; if (y > 100) y = 100;
    uint8_t sx = (uint8_t)(((x + 100) * 255) / 200);
    uint8_t sy = (uint8_t)(((y + 100) * 255) / 200);

    if (hal_espnow_switch_set_stick(sx, sy) != ESP_OK) {
        snprintf(result_buf, result_sz, "Error: ESP-NOW link not configured (set ESPCLAW_SWITCH_ESPNOW_PEER_MAC via menuconfig)");
        return false;
    }
    if (x != 0 || y != 0) {
        vTaskDelay(pdMS_TO_TICKS(hold_ms));
        hal_espnow_switch_set_stick(128, 128);
    }

    snprintf(result_buf, result_sz, "Stick to (%d,%d) for %dms", x, y, hold_ms);
    return true;
}

static bool tool_switch_link_status(const char *input_json, char *result_buf, size_t result_sz)
{
    (void)input_json;
    bool synced = hal_espnow_switch_is_synced();
    if (!synced) {
        /* Poke the link once so status reflects a fresh attempt, not stale state. */
        hal_espnow_switch_resend();
        synced = hal_espnow_switch_is_synced();
    }
    snprintf(result_buf, result_sz, synced
             ? "Linked: ESP-NOW peer configured for the WROOM-32D."
             : "Not linked: ESPCLAW_SWITCH_ESPNOW_PEER_MAC is unset or invalid - "
               "set it via menuconfig to the WROOM-32D's MAC address.");
    return true;
}
