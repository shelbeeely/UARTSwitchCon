#ifndef UARTSWITCHCON_STEAM_BLE_H
#define UARTSWITCHCON_STEAM_BLE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#define STEAM_JINGLE_TRACK_BYTES (96 * 3)
#define STEAM_JINGLE_MAX_BYTES (3 + 2 * STEAM_JINGLE_TRACK_BYTES)
#define STEAM_JINGLE_MAX_MS 15000

#define STEAM_MAP_SIZE 20
#define STEAM_PROFILE_COUNT 4
unsigned steam_profile(void);
void steam_profile_cue(unsigned profile);
void steam_trackpad_status(uint8_t settings[3], unsigned *position);
esp_err_t steam_set_trackpad(const uint8_t settings[3]);
esp_err_t steam_select_profile(unsigned profile);

#define STEAM_SCAN_LIMIT 24
typedef struct {
  uint8_t address[6];
  int8_t rssi;
  char name[25];
} steam_scan_device_t;
esp_err_t steam_scan_nearby(void);
bool steam_saved_address(uint8_t address[6]);
size_t steam_scan_results(steam_scan_device_t devices[STEAM_SCAN_LIMIT]);

typedef struct {
  uint16_t chunks; // Union of Valve state flags seen on this connection.
  uint8_t triggers[2]; // Left, right; raw 0–255.
  int16_t stick[2], left_pad[2], right_pad[2];
  int16_t accel[3], gyro[3], orientation[4];
  uint32_t extra_buttons; // Optional second group, raw.
  uint32_t raw_buttons; // Includes touch and click flags.
  int battery_percent, battery_mv; // -1 until received.
  unsigned motion_mode;
} steam_telemetry_t;

steam_telemetry_t steam_telemetry(void);
esp_err_t steam_set_motion_mode(unsigned mode);
esp_err_t steam_set_logo_brightness(unsigned percent);
int steam_battery_percent(void);
void steam_gyro_aim_settings(uint8_t settings[2]);
esp_err_t steam_set_gyro_aim(uint8_t gain, uint8_t invert);

enum { STEAM_CUE_MACRO = 1, STEAM_CUE_PROFILE = 2, STEAM_CUE_MODE = 4,
       STEAM_CUE_READY = 8, STEAM_CUE_BUTTON = 16 };
bool steam_event_cue(unsigned event);
void steam_get_qol(uint8_t config[2]);
esp_err_t steam_set_qol(const uint8_t config[2]);
esp_err_t steam_zero_gyro(void);
void steam_init(void);
bool steam_has_peer(void);
bool steam_reconnect_paused(void);
void steam_pause_reconnect(bool paused);
esp_err_t steam_reconnect_now(void);
esp_err_t steam_forget_peer(void);
enum {
  STEAM_LEFT_PAD_STEERING = 4, STEAM_LEFT_PAD_RADIAL,
  STEAM_LEFT_PAD_MODE_MAX = STEAM_LEFT_PAD_RADIAL
};
enum {
  STEAM_RIGHT_PAD_EDGE_SPIN = 5, STEAM_RIGHT_PAD_PRECISION,
  STEAM_RIGHT_PAD_MODE_MAX = STEAM_RIGHT_PAD_PRECISION
};
bool steam_read_radial_slot(uint8_t *slot);
enum { STEAM_PAD_TOGGLE_TRACKBALL = 1, STEAM_PAD_CYCLE_LEFT, STEAM_PAD_CYCLE_RIGHT, STEAM_PAD_TRACKBALL_WHILE_HELD, STEAM_PAD_SWAP_LEFT };
void steam_pad_modes(uint8_t modes[3]);
void steam_active_pad_modes(uint8_t modes[3]);
void steam_apply_pad_action(unsigned action);
void steam_hold_trackball(bool held);
bool steam_left_swapped(void);
void steam_set_left_swap(bool swapped);
esp_err_t steam_set_pad_modes(const uint8_t modes[3]);
int steam_input_age(void);
unsigned steam_rumble_gain(void);
esp_err_t steam_set_rumble_gain(unsigned gain);
esp_err_t steam_set_map(const uint8_t *map);
uint32_t steam_map_status(uint8_t map[STEAM_MAP_SIZE]);
bool steam_jingle_autoplay(void);
bool steam_jingle_custom(void);
esp_err_t steam_jingle_set_autoplay(bool enabled);
esp_err_t steam_jingle_save(const uint8_t *notes, size_t size);
#define STEAM_CHIME_TUNING_SIZE 4
// Wire order: tempo percentage, left and right gain biased by 24 dB, gap in ms.
void steam_jingle_get_tuning(uint8_t tuning[STEAM_CHIME_TUNING_SIZE]);
esp_err_t steam_jingle_set_tuning(const uint8_t *tuning);
esp_err_t steam_jingle_preview(const uint8_t *tuning);
esp_err_t steam_jingle_sweep(const uint8_t *tuning);
esp_err_t steam_jingle_play(void);
esp_err_t steam_pair(const uint8_t *address);
const char *steam_status(void);

typedef struct {
  const char *step;
  const char *issue;
  unsigned advertisements;
  int rssi;
  const char *failed_step;
  int disconnect_reason;
  int gatt_error;
} steam_diagnostics_t;

steam_diagnostics_t steam_diagnostics(void);
bool steam_read(uint8_t input[7]);
esp_err_t steam_pulse(unsigned pad);
void steam_enable_rumble(bool enabled);
bool steam_rumble_enabled(void);
void steam_switch_rumble(const uint8_t *data, size_t size);

#endif
