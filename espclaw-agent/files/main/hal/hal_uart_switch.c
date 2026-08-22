/*
 * ESPClaw - hal/hal_uart_switch.c
 * See hal_uart_switch.h. Implements the exact wire protocol used by
 * UARTSwitchCon's ESP32 firmware and its client.py reference client:
 * handshake (0xFF flush, 0x33/0xCC vanilla sync -> simplified "SYNCED"
 * input mode), 8-byte packet + CRC8, 1-byte ACK (0x90).
 */
#include "hal_uart_switch.h"
#include "config.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>

static const char *TAG = "hal_uart_switch";

#define COMMAND_SYNC_1      0x33
#define COMMAND_SYNC_2      0xCC
#define COMMAND_SYNC_START  0xFF

#define RESP_USB_ACK        0x90
#define RESP_SYNC_START     0xFF
#define RESP_SYNC_1         0xCC
#define RESP_SYNC_OK        0x33

#define SWITCH_UART_NUM   ((uart_port_t)CONFIG_ESPCLAW_SWITCH_UART_PORT)
#define SWITCH_UART_BAUD  19200

typedef struct {
    uint16_t buttons;
    uint8_t  dpad;
    uint8_t  lx;
    uint8_t  ly;
} switch_state_t;

static switch_state_t s_state = { .buttons = 0, .dpad = SWITCH_DPAD_CENTER, .lx = 128, .ly = 128 };
static bool s_inited = false;
static bool s_synced = false;

static uint8_t crc8_ccitt_update(uint8_t inCrc, uint8_t inData)
{
    uint8_t data = inCrc ^ inData;
    for (uint8_t i = 0; i < 8; i++) {
        data = (data & 0x80) ? (uint8_t)((data << 1) ^ 0x07) : (uint8_t)(data << 1);
    }
    return data;
}

static int uart_read_byte(TickType_t timeout)
{
    uint8_t b;
    int n = uart_read_bytes(SWITCH_UART_NUM, &b, 1, timeout);
    return (n == 1) ? b : -1;
}

static void uart_write_byte(uint8_t b)
{
    uart_write_bytes(SWITCH_UART_NUM, (const char *)&b, 1);
}

/* Matches client.py's force_sync(): flush, then the vanilla 0x33/0xCC
 * handshake that lands the WROOM-32D in its simplified "SYNCED" mode. */
static bool do_force_sync(void)
{
    uint8_t flush[9];
    memset(flush, COMMAND_SYNC_START, sizeof(flush));
    uart_flush_input(SWITCH_UART_NUM);
    uart_write_bytes(SWITCH_UART_NUM, (const char *)flush, sizeof(flush));

    if (uart_read_byte(pdMS_TO_TICKS(200)) != RESP_SYNC_START) return false;

    uart_write_byte(COMMAND_SYNC_1);
    if (uart_read_byte(pdMS_TO_TICKS(200)) != RESP_SYNC_1) return false;

    uart_write_byte(COMMAND_SYNC_2);
    if (uart_read_byte(pdMS_TO_TICKS(200)) != RESP_SYNC_OK) return false;

    return true;
}

/* [high, low, dpad, left_x, left_y, right_x, right_y, vendor] + CRC8.
 * Right stick is unused by this HAL - always sent centered, which the
 * WROOM-32D firmware's Joy-Con-L simplification already treats as
 * "no input" and falls back to D-pad/left-stick. */
static bool send_packet(void)
{
    uint8_t packet[8] = {
        (uint8_t)(s_state.buttons >> 8),
        (uint8_t)(s_state.buttons & 0xFF),
        s_state.dpad,
        s_state.lx,
        s_state.ly,
        128,
        128,
        0x00,
    };

    uint8_t bytes_out[9];
    memcpy(bytes_out, packet, 8);
    uint8_t crc = 0;
    for (int i = 0; i < 8; i++) crc = crc8_ccitt_update(crc, packet[i]);
    bytes_out[8] = crc;

    uart_flush_input(SWITCH_UART_NUM);
    uart_write_bytes(SWITCH_UART_NUM, (const char *)bytes_out, sizeof(bytes_out));

    return uart_read_byte(pdMS_TO_TICKS(50)) == RESP_USB_ACK;
}

/* Sends the current state, syncing first (and retrying once) if needed. */
static esp_err_t send_current_locked(void)
{
    if (!s_synced) {
        s_synced = do_force_sync();
        if (!s_synced) {
            ESP_LOGW(TAG, "could not sync with WROOM-32D");
            return ESP_FAIL;
        }
        ESP_LOGI(TAG, "synced with WROOM-32D");
    }

    if (send_packet()) return ESP_OK;

    /* One resync-and-retry before giving up, in case the link had gone stale. */
    ESP_LOGW(TAG, "no ACK, resyncing");
    s_synced = do_force_sync();
    if (s_synced && send_packet()) return ESP_OK;

    s_synced = false;
    return ESP_FAIL;
}

esp_err_t hal_uart_switch_init(void)
{
    if (s_inited) return ESP_OK;

    uart_config_t uart_config = {
        .baud_rate = SWITCH_UART_BAUD,
        .data_bits = UART_DATA_8_BITS,
        .parity    = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    esp_err_t err = uart_param_config(SWITCH_UART_NUM, &uart_config);
    if (err != ESP_OK) return err;

    err = uart_set_pin(SWITCH_UART_NUM, CONFIG_ESPCLAW_SWITCH_UART_TX_PIN,
                       CONFIG_ESPCLAW_SWITCH_UART_RX_PIN, UART_PIN_NO_CHANGE,
                       UART_PIN_NO_CHANGE);
    if (err != ESP_OK) return err;

    err = uart_driver_install(SWITCH_UART_NUM, 256, 256, 0, NULL, 0);
    if (err != ESP_OK) return err;

    s_inited = true;
    ESP_LOGI(TAG, "uart link on port %d, TX=GPIO%d RX=GPIO%d", SWITCH_UART_NUM,
             CONFIG_ESPCLAW_SWITCH_UART_TX_PIN, CONFIG_ESPCLAW_SWITCH_UART_RX_PIN);
    return ESP_OK;
}

bool hal_uart_switch_is_synced(void)
{
    return s_synced;
}

esp_err_t hal_uart_switch_set_buttons(uint16_t mask, bool pressed)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    if (pressed) {
        s_state.buttons |= mask;
    } else {
        s_state.buttons &= (uint16_t)~mask;
    }
    return send_current_locked();
}

esp_err_t hal_uart_switch_set_dpad(uint8_t dpad)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    s_state.dpad = dpad;
    return send_current_locked();
}

esp_err_t hal_uart_switch_set_stick(uint8_t x, uint8_t y)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    s_state.lx = x;
    s_state.ly = y;
    return send_current_locked();
}

esp_err_t hal_uart_switch_resend(void)
{
    if (!s_inited) return ESP_ERR_INVALID_STATE;
    return send_current_locked();
}
