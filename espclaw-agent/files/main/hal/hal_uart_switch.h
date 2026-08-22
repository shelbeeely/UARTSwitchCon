/*
 * ESPClaw - hal/hal_uart_switch.h
 * UART HAL for the UARTSwitchCon link: relays controller state to a
 * separate ESP32-WROOM-32D board (running UARTSwitchCon/ESP32) over a
 * wired UART, using the wire protocol from
 * UARTSwitchCon/AVR/source/firmware/utils/client.py (handshake, packet
 * layout, CRC8). The WROOM-32D does all Bluetooth Classic HID work to the
 * Nintendo Switch - this module never touches Bluetooth.
 */
#ifndef HAL_UART_SWITCH_H
#define HAL_UART_SWITCH_H

#include "esp_err.h"
#include <stdint.h>
#include <stdbool.h>

/* Bit values - must match UARTSwitchCon's client.py BTN_* constants */
#define SWITCH_BTN_Y        0x0001
#define SWITCH_BTN_B        0x0002
#define SWITCH_BTN_A        0x0004
#define SWITCH_BTN_X        0x0008
#define SWITCH_BTN_L        0x0010
#define SWITCH_BTN_R        0x0020
#define SWITCH_BTN_ZL       0x0040
#define SWITCH_BTN_ZR       0x0080
#define SWITCH_BTN_MINUS    0x0100
#define SWITCH_BTN_PLUS     0x0200
#define SWITCH_BTN_LCLICK   0x0400
#define SWITCH_BTN_RCLICK   0x0800
#define SWITCH_BTN_HOME     0x1000
#define SWITCH_BTN_CAPTURE  0x2000
#define SWITCH_BTN_SL       0x4000
#define SWITCH_BTN_SR       0x8000

/* Dpad values - must match UARTSwitchCon's A_DPAD_* constants */
#define SWITCH_DPAD_CENTER  0x08
#define SWITCH_DPAD_U       0x00
#define SWITCH_DPAD_UR      0x01
#define SWITCH_DPAD_R       0x02
#define SWITCH_DPAD_DR      0x03
#define SWITCH_DPAD_D       0x04
#define SWITCH_DPAD_DL      0x05
#define SWITCH_DPAD_L       0x06
#define SWITCH_DPAD_UL      0x07

/* Initialise the UART link (call once at startup). Does not block on sync -
 * the handshake happens lazily on first send. */
esp_err_t hal_uart_switch_init(void);

/* True once the WROOM-32D has ack'd the sync handshake. */
bool hal_uart_switch_is_synced(void);

/* Set/clear button bits in the persistent state and send it immediately.
 * `mask` may combine multiple SWITCH_BTN_* bits. */
esp_err_t hal_uart_switch_set_buttons(uint16_t mask, bool pressed);

/* Set the dpad direction (one SWITCH_DPAD_* value) and send immediately. */
esp_err_t hal_uart_switch_set_dpad(uint8_t dpad);

/* Set the left stick position (0-255, 128=center) and send immediately. */
esp_err_t hal_uart_switch_set_stick(uint8_t x, uint8_t y);

/* Re-send the current persistent state (buttons/dpad/stick unchanged). */
esp_err_t hal_uart_switch_resend(void);

#endif /* HAL_UART_SWITCH_H */
