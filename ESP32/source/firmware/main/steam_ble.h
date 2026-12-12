#ifndef UARTSWITCHCON_STEAM_BLE_H
#define UARTSWITCHCON_STEAM_BLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

void steam_init(void);
esp_err_t steam_pair(void);
const char *steam_status(void);
bool steam_read(uint8_t input[7]);
esp_err_t steam_pulse(unsigned pad);
void steam_enable_rumble(bool enabled);
bool steam_rumble_enabled(void);
void steam_switch_rumble(const uint8_t *data, size_t size);

#endif
