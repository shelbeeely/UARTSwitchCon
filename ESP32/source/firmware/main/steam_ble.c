#include <limits.h>
#include "steam_ble.h"

#include <stdlib.h>
#include <string.h>
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <math.h>
#include "nvs.h"

typedef enum { STARTING, IDLE, SCANNING, CONNECTING, CONFIGURING, READY, ERROR, NOT_FOUND } steam_state_t;
static volatile steam_state_t state;
static volatile bool forward_rumble;
static volatile bool reconnect_paused;
static SemaphoreHandle_t peer_lock;
static volatile uint8_t rumble_gain = 70;
static volatile TickType_t last_input_at;
static volatile bool input_seen;
static uint8_t pad_modes[3]; // left mode, right mode, touch/click feedback strength
static uint8_t active_pad_modes[2];
static bool trackball_held, left_swapped;
static unsigned hold_generation;
static unsigned emitted_right_mode, emitted_hold_generation;
static int16_t previous_rx, previous_ry;
static TickType_t last_right_move;
static volatile uint8_t coast_units = 65; // 10 ms units
static volatile uint8_t cue_flags = STEAM_CUE_PROFILE;
static int16_t gyro_yaw_zero, gyro_pitch_zero;
typedef struct {
  uint8_t input[7];
  uint8_t right_mode, absolute_x, absolute_y;
  unsigned hold_generation;
  bool coasting;
  TickType_t released_at;
} steam_frame_t;
static int velocity_x, velocity_y;
static unsigned previous_touch;
static uint32_t previous_pad_buttons;
static TickType_t last_pad_feedback[2];
static esp_err_t pulse_pad(unsigned pad, unsigned hz, unsigned duration);

static const char *volatile setup_step = "idle";
static const char *volatile last_issue = "";
static const char *volatile failed_step = "";
static volatile int disconnect_reason = -1;
static volatile int gatt_error = -1;
static volatile unsigned advertisements;
static volatile int match_rssi = 127;
static volatile bool jingle_playing;
static volatile uint32_t link_generation;
static QueueHandle_t saved_jingle, pending_jingle, pending_cue;
static TaskHandle_t jingle_worker;
typedef struct { unsigned event; uint32_t link; } cue_request_t;

typedef struct {
  uint16_t length;
  uint8_t notes[STEAM_JINGLE_TRACK_BYTES];
} jingle_track_t;

enum { LEFT_PAD, RIGHT_PAD, PAD_COUNT };

typedef struct {
  jingle_track_t tracks[PAD_COUNT];
} jingle_t;

typedef struct {
  uint32_t link;
  jingle_t score;
  uint8_t tuning[STEAM_CHIME_TUNING_SIZE];
} jingle_request_t;

static portMUX_TYPE tuning_lock = portMUX_INITIALIZER_UNLOCKED;
static uint8_t chime_tuning[STEAM_CHIME_TUNING_SIZE] = {100, 24, 24, 20};

static bool valid_tuning(const uint8_t *tuning) {
  return tuning[0] >= 70 && tuning[0] <= 130 &&
      tuning[1] <= 24 && tuning[2] <= 24 && tuning[3] <= 80;
}

void steam_jingle_get_tuning(uint8_t tuning[STEAM_CHIME_TUNING_SIZE]) {
  portENTER_CRITICAL(&tuning_lock);
  memcpy(tuning, chime_tuning, sizeof(chime_tuning));
  portEXIT_CRITICAL(&tuning_lock);
}

esp_err_t steam_jingle_set_tuning(const uint8_t *tuning) {
  if (!valid_tuning(tuning)) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  result = nvs_set_blob(handle, "tuning", tuning, sizeof(chime_tuning));
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    portENTER_CRITICAL(&tuning_lock);
    memcpy(chime_tuning, tuning, sizeof(chime_tuning));
    portEXIT_CRITICAL(&tuning_lock);
  }
  return result;
}

// Dragonborn - Optimized Connection Chime, 112 BPM.
// Each note stores its MIDI pitch and little-endian duration in milliseconds.
static const jingle_t default_jingle = {.tracks = {
  [LEFT_PAD] = {30, {
      59, 12, 1,  59, 12, 1,  59, 47, 4,  66, 24, 2,
      55, 12, 1,  55, 12, 1,  55, 47, 4,  57, 24, 2,
      54, 47, 4,  59, 48, 4,
  }},
  [RIGHT_PAD] = {39, {
      59, 12, 1,  61, 12, 1,  62, 47, 4,  59, 12, 1,
      61, 12, 1,  62, 47, 4,  59, 12, 1,  61, 12, 1,
      62, 24, 2,  64, 12, 1,  61, 11, 1,  62, 24, 2,
      59, 48, 4,
  }},
}};
enum { JINGLE_MIN_PITCH = 24, JINGLE_MAX_PITCH = 107 };
// C1 through B1 half periods in microseconds, scaled down for higher octaves.
static const uint16_t half_period_us[] = {
  15289, 14431, 13621, 12856, 12135, 11454, 10811, 10204, 9631, 9091, 8581, 8099,
};
static volatile bool jingle_autoplay = true;
static volatile bool jingle_custom;
static esp_gatt_if_t client = ESP_GATT_IF_NONE;
static uint16_t connection, service_start, service_end, input_handle, feature_handle;
static uint16_t input_cccd, battery_handle;
static volatile unsigned motion_mode;
static portMUX_TYPE telemetry_lock = portMUX_INITIALIZER_UNLOCKED;
static steam_telemetry_t telemetry = {.battery_percent = -1, .battery_mv = -1};
static TickType_t battery_percent_at, battery_mv_at, gyro_sample_at;
static uint8_t gyro_aim_settings[2]; // gain (zero disables), inversion mask
static volatile int motion_wire_mode = -1;
static esp_err_t sync_motion_mode(unsigned requested);
static bool gameplay_gyro_enabled(void);
enum { SAN_ANDREAS_MODERN_PROFILE = 3, GYRO_PULL_ON = 36, GYRO_PULL_OFF = 26 };
#define BATTERY_FRESH_MS 120000

steam_telemetry_t steam_telemetry(void) {
  const TickType_t now = xTaskGetTickCount();
  portENTER_CRITICAL(&telemetry_lock);
  steam_telemetry_t sample = telemetry;
  if (now - battery_percent_at > pdMS_TO_TICKS(BATTERY_FRESH_MS)) sample.battery_percent = -1;
  if (now - battery_mv_at > pdMS_TO_TICKS(BATTERY_FRESH_MS)) sample.battery_mv = -1;
  portEXIT_CRITICAL(&telemetry_lock);
  sample.motion_mode = motion_mode;
  return sample;
}

int steam_battery_percent(void) {
  const TickType_t now = xTaskGetTickCount();
  portENTER_CRITICAL(&telemetry_lock);
  const int percent = now - battery_percent_at <= pdMS_TO_TICKS(BATTERY_FRESH_MS) ?
      telemetry.battery_percent : -1;
  portEXIT_CRITICAL(&telemetry_lock);
  return percent;
}

static bool setup_auth_retry;
static esp_gatt_auth_req_t steam_auth = ESP_GATT_AUTH_REQ_NONE;
static esp_bd_addr_t peer, remembered_peer;
static const esp_bd_addr_t default_steam_peer = {0xdb, 0xdd, 0xe1, 0x2f, 0x67, 0x04};
static const esp_bd_addr_t empty_steam_peer = {0};
static portMUX_TYPE scan_lock = portMUX_INITIALIZER_UNLOCKED;
static bool peer_remembered;
static bool manual_target, extend_manual_scan;
static esp_bd_addr_t manual_peer;
static volatile bool reconnect_scan;
static volatile bool directed_scan_unsupported;
static volatile bool using_directed_scan;
static QueueHandle_t paired_peers;
static volatile bool browse_scan;
static size_t scan_count;
static steam_scan_device_t scan_devices[STEAM_SCAN_LIMIT];
typedef struct {
  esp_ble_addr_type_t type;
  TickType_t seen_at;
  bool connectable;
} scan_link_t;
static scan_link_t scan_links[STEAM_SCAN_LIMIT];
static esp_ble_addr_type_t opening_type;
static bool open_after_scan;
static esp_err_t start_scan(bool reconnect, const uint8_t *address, bool browse);
static QueueHandle_t frames, radial_clicks;
static int previous_radial_slot = -1;
static bool steering_centered;
static uint8_t segments[8 * 18], next_segment;
static volatile uint32_t buttons;
static int16_t lx, ly, px, py, rx, ry;

static const esp_bt_uuid_t valve_service = {
  .len = ESP_UUID_LEN_128,
  .uuid.uuid128 = {0xf3,0xe5,0x31,0x71,0x56,0x38,0x02,0xb4,0x13,0x43,0x35,0x17,0x32,0x6c,0x0f,0x10},
};
static const uint8_t neutral[7] = {0,0,8,128,128,128,128};

static uint16_t read16(const uint8_t *bytes) {
  return bytes[0] | ((uint16_t)bytes[1] << 8);
}

static uint8_t axis(int16_t value, bool invert) {
  if (value > -1800 && value < 1800) return 128;
  const uint8_t normalized = ((int32_t)value + 32768) >> 8;
  return invert ? 255 - normalized : normalized;
}

// Input indices 0–18 are their report bits. Index 19 is the stick click (bit 22).
static const uint8_t default_map[STEAM_MAP_SIZE] = {
  8,7,6,5,1,2,4,3,15,17,18,16,9,13,10,0,0,19,12,11
};
static uint8_t button_map[STEAM_MAP_SIZE];
static portMUX_TYPE map_lock = portMUX_INITIALIZER_UNLOCKED;

static bool valid_map(const uint8_t *map) {
  for (unsigned i = 0; i < STEAM_MAP_SIZE; ++i) {
    if (map[i] > 19 || (map[i] == 19 && i != 17)) return false;
  }
  return true;
}

static unsigned active_profile;
// Gain percentage, dead zone percentage, invert Y.
static uint8_t trackpad_settings[3] = {100, 5, 0};
static volatile uint16_t trackpad_position = 0x8080;

static bool valid_trackpad(const uint8_t *settings) {
  return settings[0] >= 25 && settings[0] <= 200 && settings[1] <= 35 && settings[2] <= 1;
}

void steam_trackpad_status(uint8_t settings[3], unsigned *position) {
  portENTER_CRITICAL(&map_lock);
  memcpy(settings, trackpad_settings, 3);
  *position = trackpad_position;
  portEXIT_CRITICAL(&map_lock);
}

esp_err_t steam_set_trackpad(const uint8_t settings[3]) {
  if (!valid_trackpad(settings)) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  const char key[] = {'t', '0' + active_profile, 0};
  result = nvs_set_blob(handle, key, settings, 3);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    portENTER_CRITICAL(&map_lock);
    memcpy(trackpad_settings, settings, 3);
    portEXIT_CRITICAL(&map_lock);
  }
  return result;
}

unsigned steam_profile(void) {
  return active_profile;
}

static void load_map(unsigned profile) {
  uint8_t map[STEAM_MAP_SIZE];
  memcpy(map, default_map, sizeof(map));
  uint8_t settings[3] = {100, 5, 0};
  uint8_t modes[3] = {0, 0, 0};
  nvs_handle_t handle;
  const char key[] = {'m', '0' + profile, 0};
  if (nvs_open("steam_chime", NVS_READONLY, &handle) == ESP_OK) {
    uint8_t saved[STEAM_MAP_SIZE];
    size_t size = sizeof(saved);
    if (nvs_get_blob(handle, profile ? key : "button_map", saved, &size) == ESP_OK &&
        size == sizeof(saved) && valid_map(saved)) memcpy(map, saved, sizeof(saved));
    const char tune_key[] = {'t', '0' + profile, 0};
    size = 3;
    if (nvs_get_blob(handle, tune_key, saved, &size) == ESP_OK &&
        size == 3 && valid_trackpad(saved)) memcpy(settings, saved, 3);
    const char mode_key[] = {'p', '0' + profile, 0};
    size = 3;
    if (nvs_get_blob(handle, mode_key, saved, &size) == ESP_OK && size == 3 &&
        saved[0] <= STEAM_LEFT_PAD_MODE_MAX && saved[1] <= STEAM_RIGHT_PAD_MODE_MAX && saved[2] <= 100) memcpy(modes, saved, 3);
    nvs_close(handle);
  }
  portENTER_CRITICAL(&map_lock);
  memcpy(button_map, map, sizeof(button_map));
  memcpy(trackpad_settings, settings, 3);
  memcpy(pad_modes, modes, 3);
  memcpy(active_pad_modes, modes, sizeof(active_pad_modes));
  trackpad_position = 0x8080;
  portEXIT_CRITICAL(&map_lock);
  if (radial_clicks) xQueueReset(radial_clicks);
}

void steam_pad_modes(uint8_t modes[3]) {
  portENTER_CRITICAL(&map_lock);
  memcpy(modes, pad_modes, 3);
  portEXIT_CRITICAL(&map_lock);
}

static unsigned effective_pad_modes(uint8_t modes[3]) {
  portENTER_CRITICAL(&map_lock);
  memcpy(modes, active_pad_modes, sizeof(active_pad_modes));
  if (trackball_held) modes[1] = 1;
  modes[2] = pad_modes[2];
  const unsigned generation = hold_generation;
  portEXIT_CRITICAL(&map_lock);
  return generation;
}

void steam_active_pad_modes(uint8_t modes[3]) {
  effective_pad_modes(modes);
}

void steam_hold_trackball(bool held) {
  portENTER_CRITICAL(&map_lock);
  if (trackball_held != held) {
    trackball_held = held;
    ++hold_generation;
  }
  portEXIT_CRITICAL(&map_lock);
}

bool steam_left_swapped(void) {
  portENTER_CRITICAL(&map_lock);
  const bool swapped = left_swapped;
  portEXIT_CRITICAL(&map_lock);
  return swapped;
}

void steam_set_left_swap(bool swapped) {
  portENTER_CRITICAL(&map_lock);
  left_swapped = swapped;
  portEXIT_CRITICAL(&map_lock);
}

void steam_apply_pad_action(unsigned action) {
  portENTER_CRITICAL(&map_lock);
  switch (action) {
    case STEAM_PAD_SWAP_LEFT:
      left_swapped = !left_swapped;
      break;
    case STEAM_PAD_TOGGLE_TRACKBALL:
      active_pad_modes[1] = active_pad_modes[1] == 1 ? 0 : 1;
      break;
    case STEAM_PAD_CYCLE_LEFT:
      active_pad_modes[0] = (active_pad_modes[0] + 1) % (STEAM_LEFT_PAD_MODE_MAX + 1);
      break;
    case STEAM_PAD_CYCLE_RIGHT:
      active_pad_modes[1] = (active_pad_modes[1] + 1) % (STEAM_RIGHT_PAD_MODE_MAX + 1);
      break;
  }
  portEXIT_CRITICAL(&map_lock);
}

esp_err_t steam_set_pad_modes(const uint8_t modes[3]) {
  if (modes[0] > STEAM_LEFT_PAD_MODE_MAX || modes[1] > STEAM_RIGHT_PAD_MODE_MAX || modes[2] > 100) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  const char key[] = {'p', '0' + active_profile, 0};
  result = nvs_set_blob(handle, key, modes, 3);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    portENTER_CRITICAL(&map_lock);
    memcpy(pad_modes, modes, 3);
    memcpy(active_pad_modes, modes, sizeof(active_pad_modes));
    portEXIT_CRITICAL(&map_lock);
  }
  return result;
}

int steam_input_age(void) {
  if (!input_seen) return -1;
  return (int)((xTaskGetTickCount() - last_input_at) * portTICK_PERIOD_MS);
}

esp_err_t steam_select_profile(unsigned profile) {
  if (profile >= STEAM_PROFILE_COUNT) return ESP_ERR_INVALID_ARG;
  if (profile == active_profile) return ESP_OK;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  result = nvs_set_u8(handle, "profile", profile);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    load_map(profile);
    active_profile = profile;
    // Discard a queued report generated under the previous mapping.
    steam_frame_t centered = {.absolute_x = 128, .absolute_y = 128};
    memcpy(centered.input, neutral, sizeof(centered.input));
    if (frames) xQueueOverwrite(frames, &centered);
    if (state == READY) sync_motion_mode(motion_mode);
  }
  return result;
}

esp_err_t steam_set_map(const uint8_t *map) {
  if (!map) map = default_map;
  if (!valid_map(map)) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  const char key[] = {'m', '0' + active_profile, 0};
  result = nvs_set_blob(handle, active_profile ? key : "button_map", map, STEAM_MAP_SIZE);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    portENTER_CRITICAL(&map_lock);
    memcpy(button_map, map, sizeof(button_map));
    portEXIT_CRITICAL(&map_lock);
  }
  return result;
}

uint32_t steam_map_status(uint8_t map[STEAM_MAP_SIZE]) {
  if (map) {
    portENTER_CRITICAL(&map_lock);
    memcpy(map, button_map, sizeof(button_map));
    portEXIT_CRITICAL(&map_lock);
  }
  const uint32_t raw = buttons;
  return state == READY ? (raw & 0x7ffff) | ((raw & 0x400000) >> 3) : 0;
}

static uint8_t trackpad_axis(int16_t value, unsigned gain, unsigned dead_zone, bool invert) {
  int magnitude = value < 0 ? -(int)value : value;
  const int threshold = 32767 * dead_zone / 100;
  if (magnitude <= threshold) return 128;
  magnitude = (magnitude - threshold) * (int)gain / 100;
  int output = magnitude * 128 / (32767 - threshold);
  if ((value < 0) != invert) output = -output;
  output += 128;
  return output < 0 ? 0 : output > 255 ? 255 : output;
}

// Cardinal sectors share the four profile macro slots in clockwise order.
static int radial_slot(int16_t x, int16_t y) {
  const int ax = abs((int)x), ay = abs((int)y);
  if (ax < 8500 && ay < 8500) return -1;
  if (ay >= ax) return y > 0 ? 0 : 2;
  return x > 0 ? 1 : 3;
}

bool steam_read_radial_slot(uint8_t *slot) {
  if (!radial_clicks || xQueueReceive(radial_clicks, slot, 0) != pdTRUE) return false;
  uint8_t modes[3];
  steam_active_pad_modes(modes);
  return state == READY && modes[0] == STEAM_LEFT_PAD_RADIAL;
}

static int16_t precision_axis(int16_t value, unsigned dead_zone) {
  // Keep the configured dead zone and full range while softening the response.
  const int threshold = 32767 * dead_zone / 100;
  int magnitude = abs((int)value);
  if (magnitude <= threshold) return value;
  if (magnitude > 32767) magnitude = 32767;
  const int range = 32767 - threshold;
  const int linear = magnitude - threshold;
  const int squared = linear * linear / range;
  const int cubic = squared * linear / range;
  const int curved = threshold + (linear + 3 * cubic) / 4;
  return value < 0 ? -curved : curved;
}

static void emit_frame(bool right_moved) {
  static TickType_t released_at;
  const TickType_t now = xTaskGetTickCount();
  uint8_t map[STEAM_MAP_SIZE];
  const uint32_t pressed = steam_map_status(map);
  steam_frame_t report = {0};
  uint8_t modes[3];
  report.hold_generation = effective_pad_modes(modes);
  const bool swap_left = steam_left_swapped();
  uint32_t controls = pressed;
  if (swap_left) {
    const uint32_t clicks = controls & ((1U << 17) | (1U << 19));
    controls ^= clicks;
    controls |= ((clicks & (1U << 17)) << 2) | ((clicks & (1U << 19)) >> 2);
  }
  if (modes[0] == STEAM_LEFT_PAD_RADIAL) controls &= ~(1U << 17);
  uint32_t mapped = 0;
  for (unsigned i = 0; i < STEAM_MAP_SIZE; ++i) {
    if (controls & (1U << i)) mapped |= 1U << map[i];
  }
  uint8_t *frame = report.input;
  memcpy(frame, neutral, sizeof(report.input));
  frame[1] = mapped >> 1;
  frame[0] = (mapped >> 9) & 0x3f;
  int x = !!(mapped & (1U << 17)) - !!(mapped & (1U << 18));
  int y = !!(mapped & (1U << 16)) - !!(mapped & (1U << 15));
  report.right_mode = modes[1];
  const uint32_t raw = buttons;
  const bool physical_left_touch = raw & 0x80000;
  const int16_t left_pad_x = swap_left ? lx : px;
  const int16_t left_pad_y = swap_left ? ly : py;
  const int16_t left_stick_x = swap_left ? (physical_left_touch ? px : 0) : lx;
  const int16_t left_stick_y = swap_left ? (physical_left_touch ? py : 0) : ly;
  const bool left_touch = swap_left ?
      abs((int)lx) > 8500 || abs((int)ly) > 8500 || (pressed & (1U << 19)) :
      physical_left_touch;
  const bool right_touch = raw & 0x100000;
  const bool pad_uses_stick = modes[0] == 2 || modes[0] == STEAM_LEFT_PAD_STEERING;
  if (!(mapped & (15U << 15))) {
    if ((modes[0] == 0 && (mapped & (1U << 19))) || (left_touch && (modes[0] == 1 || (swap_left && pad_uses_stick)))) {
      x = (left_pad_x > 9000) - (left_pad_x < -9000);
      y = (left_pad_y < -9000) - (left_pad_y > 9000);
    } else if (modes[1] == 2 && right_touch) {
      x = (rx > 9000) - (rx < -9000);
      y = (ry < -9000) - (ry > 9000);
    }
  }
  static const uint8_t hats[3][3] = {{7,0,1},{6,8,2},{5,4,3}};
  frame[2] = hats[y + 1][x + 1];
  const bool steering = modes[0] == STEAM_LEFT_PAD_STEERING && left_touch;
  const bool pad_as_stick = left_touch && pad_uses_stick;
  // When swapped, the real stick in a stick-like pad mode must not override the pad.
  frame[3] = axis(!swap_left && pad_as_stick ? left_pad_x : left_stick_x, false);
  frame[4] = axis(!swap_left && steering ? 0 : !swap_left && pad_as_stick ? left_pad_y : left_stick_y, true);

  const unsigned touch = (physical_left_touch ? 1 : 0) | (right_touch ? 2 : 0);
  const bool previous_right = previous_touch & 2;
  const bool edge_spin = modes[1] == STEAM_RIGHT_PAD_EDGE_SPIN;
  const bool trackball = modes[1] == 1;
  if (modes[1] != emitted_right_mode || report.hold_generation != emitted_hold_generation ||
      (right_touch && !previous_right)) {
    velocity_x = velocity_y = 0;
    last_right_move = now;
  } else if ((trackball || edge_spin) && right_touch && right_moved) {
    const unsigned elapsed = (now - last_right_move) * portTICK_PERIOD_MS;
    const unsigned ms = elapsed < 5 ? 5 : elapsed > 50 ? 50 : elapsed;
    // Weight the latest movement most heavily so a quick flick can accelerate or reverse.
    velocity_x = (velocity_x + ((int)rx - previous_rx) * 21 / (int)ms) / 4;
    velocity_y = (velocity_y + ((int)ry - previous_ry) * 21 / (int)ms) / 4;
    last_right_move = now;
  } else if (!right_touch && previous_right) {
    released_at = now;
    if (now - last_right_move > pdMS_TO_TICKS(75)) velocity_x = velocity_y = 0;
  }
  emitted_right_mode = modes[1];
  emitted_hold_generation = report.hold_generation;
  previous_rx = rx;
  previous_ry = ry;
  uint8_t settings[3];
  unsigned unused;
  steam_trackpad_status(settings, &unused);
  report.absolute_x = right_touch ? trackpad_axis(rx, settings[0], settings[1], false) : 128;
  report.absolute_y = right_touch ? trackpad_axis(ry, settings[0], settings[1], !settings[2]) : 128;
  if (trackball || (edge_spin && right_touch)) {
    const bool stale = right_touch && now - last_right_move > pdMS_TO_TICKS(50);
    const int vx = stale ? 0 : velocity_x > 32767 ? 32767 : velocity_x < -32767 ? -32767 : velocity_x;
    const int vy = stale ? 0 : velocity_y > 32767 ? 32767 : velocity_y < -32767 ? -32767 : velocity_y;
    const uint32_t radius_sq = (uint32_t)((int)rx * rx) + (uint32_t)((int)ry * ry);
    const bool on_rim = edge_spin && radius_sq >= 25500U * 25500U;
    frame[5] = trackpad_axis(on_rim ? rx : vx, settings[0], settings[1], false);
    frame[6] = trackpad_axis(on_rim ? ry : vy, settings[0], settings[1], !settings[2]);
    report.coasting = trackball && !right_touch;
    report.released_at = released_at;
  } else if (modes[1] == 0 || modes[1] == 3) {
    frame[5] = report.absolute_x;
    if (modes[1] == 0) frame[6] = report.absolute_y;
  } else if (modes[1] == STEAM_RIGHT_PAD_PRECISION && right_touch) {
    frame[5] = trackpad_axis(precision_axis(rx, settings[1]), settings[0], settings[1], false);
    frame[6] = trackpad_axis(precision_axis(ry, settings[1]), settings[0], settings[1], !settings[2]);
  }
  const unsigned touched = touch & ~previous_touch;
  const uint32_t clicked = (raw & ~previous_pad_buttons) >> 17;
  const int selection = modes[0] == STEAM_LEFT_PAD_RADIAL && left_touch ? radial_slot(left_pad_x, left_pad_y) : -1;
  const unsigned radial_click = swap_left ? 22 : 17;
  if (selection >= 0 && ((raw & ~previous_pad_buttons) & (1U << radial_click)) && radial_clicks) {
    const uint8_t slot = selection;
    xQueueOverwrite(radial_clicks, &slot);
  }
  const bool at_steering_center = steering && !swap_left && abs((int)left_pad_x) <= 3500;
  if (modes[2] && !jingle_playing) {
    for (unsigned pad = 0; pad < 2; ++pad) {
      const unsigned bit = 1U << pad;
      if (clicked & bit) {
        pulse_pad(pad, 270, 8 + modes[2] / 4);
      } else if (((touched & bit) || (pad == 0 && ((selection >= 0 && selection != previous_radial_slot) ||
                   (at_steering_center && !steering_centered)))) &&
                 now - last_pad_feedback[pad] >= pdMS_TO_TICKS(45)) {
        pulse_pad(pad, 410, 4 + modes[2] / 8);
      } else {
        continue;
      }
      last_pad_feedback[pad] = now;
    }
  }
  previous_radial_slot = selection;
  steering_centered = at_steering_center;
  previous_touch = touch;
  previous_pad_buttons = raw;
  trackpad_position = frame[5] | ((uint16_t)frame[6] << 8);
  xQueueOverwrite(frames, &report);
}

// Valve BLE state reports include only the chunks that changed.
static void parse_state(const uint8_t *data, size_t length) {
  if (length < 2 || (data[0] & 15) != 4) return;
  const uint16_t flags = read16(data) & 0xfff0;
  const uint8_t sizes[] = {3,2,3,4,4,4,6,6,8};
  size_t required = 2;
  for (unsigned i = 0; i < sizeof(sizes); ++i) {
    if (flags & (0x10U << i)) required += sizes[i];
  }
  if (length < required) return;
  size_t offset = 2;
  portENTER_CRITICAL(&telemetry_lock);
  telemetry.chunks |= flags;
  for (unsigned i = 0; i < sizeof(sizes); ++i) {
    if (!(flags & (0x10U << i))) continue;
    const uint8_t *chunk = data + offset;
    switch (i) {
      case 0:
        buttons = chunk[0] | ((uint32_t)chunk[1] << 8) | ((uint32_t)chunk[2] << 16);
        telemetry.raw_buttons = buttons;
        break;
      case 1:
        memcpy(telemetry.triggers, chunk, 2);
        break;
      case 2:
        telemetry.extra_buttons = chunk[0] | ((uint32_t)chunk[1] << 8) | ((uint32_t)chunk[2] << 16);
        break;
      case 3:
        telemetry.stick[0] = lx = (int16_t)read16(chunk);
        telemetry.stick[1] = ly = (int16_t)read16(chunk + 2);
        break;
      case 4:
        telemetry.left_pad[0] = px = (int16_t)read16(chunk);
        telemetry.left_pad[1] = py = (int16_t)read16(chunk + 2);
        break;
      case 5:
        telemetry.right_pad[0] = rx = (int16_t)read16(chunk);
        telemetry.right_pad[1] = ry = (int16_t)read16(chunk + 2);
        break;
      case 6:
      case 7:
      case 8: {
        int16_t *values = i == 6 ? telemetry.accel : i == 7 ? telemetry.gyro : telemetry.orientation;
        for (unsigned j = 0; j < sizes[i] / 2; ++j) values[j] = (int16_t)read16(chunk + 2 * j);
        if (i == 7) gyro_sample_at = xTaskGetTickCount();
        break;
      }
    }
    offset += sizes[i];
  }
  portEXIT_CRITICAL(&telemetry_lock);
  last_input_at = xTaskGetTickCount();
  input_seen = true;
  emit_frame((flags & 0x200) != 0);
}

static void parse_valve_report(const uint8_t *data, size_t length) {
  if (length >= 1 && (data[0] & 15) == 5) {
    // The observed 2015 BLE status layout contains millivolts, not a verified percentage.
    if (length < 13 || data[1] != 0x55 || data[2] != 0x02) return;
    const unsigned mv = read16(data + 11);
    if (mv < 1000 || mv > 4000) return;
    const TickType_t now = xTaskGetTickCount();
    portENTER_CRITICAL(&telemetry_lock);
    telemetry.battery_mv = mv;
    battery_mv_at = now;
    portEXIT_CRITICAL(&telemetry_lock);
    return;
  }
  parse_state(data, length);
}

static void notification(const uint8_t *data, size_t length) {
  if (length == 20 && data[0] == 3) {
    ++data;
    --length;
  }
  if (length < 2 || length > 19 || !(data[0] & 0x80)) return;
  const unsigned index = data[0] & 7;
  if (!index) next_segment = 0;
  if (index != next_segment || (!(data[0] & 0x40) && length != 19)) {
    next_segment = 0;
    return;
  }
  memcpy(segments + index * 18, data + 1, length - 1);
  next_segment++;
  if (data[0] & 0x40) {
    parse_valve_report(segments, index * 18 + length - 1);
    next_segment = 0;
  }
}

static esp_err_t feature(uint8_t *packet, size_t length) {
  if (!feature_handle) return ESP_ERR_INVALID_STATE;
  uint8_t report[19] = {0xc0};
  if (length > sizeof(report) - 1) return ESP_ERR_INVALID_SIZE;
  memcpy(report + 1, packet, length);
  if (length >= 3 && packet[0] == 0x8f && packet[2] < 2) report[3] ^= 1;
  return esp_ble_gattc_write_char(client, connection, feature_handle,
      sizeof(report), report, ESP_GATT_WRITE_TYPE_RSP, steam_auth);
}

static esp_err_t valve_setting(uint8_t id, uint8_t value) {
  if (state != READY) return ESP_ERR_INVALID_STATE;
  uint8_t packet[] = {0x87, 3, id, value, 0};
  return feature(packet, sizeof(packet));
}

esp_err_t steam_set_logo_brightness(unsigned percent) {
  if (percent > 100) return ESP_ERR_INVALID_ARG;
  return valve_setting(45, percent); // LED_USER_BRIGHTNESS
}

void steam_gyro_aim_settings(uint8_t settings[2]) {
  portENTER_CRITICAL(&telemetry_lock);
  memcpy(settings, gyro_aim_settings, sizeof(gyro_aim_settings));
  portEXIT_CRITICAL(&telemetry_lock);
}

static bool gameplay_gyro_enabled(void) {
  uint8_t aim[2];
  steam_gyro_aim_settings(aim);
  return steam_profile() == SAN_ANDREAS_MODERN_PROFILE && aim[0];
}

static esp_err_t sync_motion_mode(unsigned requested) {
  const bool gameplay = gameplay_gyro_enabled();
  // Temporarily prioritize raw motion for gameplay, then restore the monitor's mode.
  const uint8_t value = gameplay || requested == 1 ? 0x18 : requested == 2 ? 0x04 : 0;
  if (value == motion_wire_mode) return ESP_OK;
  const esp_err_t result = valve_setting(48, value);
  if (result == ESP_OK) {
    portENTER_CRITICAL(&telemetry_lock);
    telemetry.chunks &= ~0x1c00;
    portEXIT_CRITICAL(&telemetry_lock);
    motion_wire_mode = value;
  }
  return result;
}

esp_err_t steam_set_motion_mode(unsigned mode) {
  if (mode > 2) return ESP_ERR_INVALID_ARG;
  if (state != READY) return ESP_ERR_INVALID_STATE;
  const esp_err_t result = sync_motion_mode(mode);
  if (result == ESP_OK) motion_mode = mode;
  return result;
}

esp_err_t steam_set_gyro_aim(uint8_t gain, uint8_t invert) {
  if ((gain && gain < 25) || gain > 200 || invert > 3) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  const uint8_t settings[] = {gain, invert};
  result = nvs_set_blob(handle, "gyro_aim", settings, sizeof(settings));
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result != ESP_OK) return result;
  portENTER_CRITICAL(&telemetry_lock);
  memcpy(gyro_aim_settings, settings, sizeof(settings));
  portEXIT_CRITICAL(&telemetry_lock);
  if (state == READY) sync_motion_mode(motion_mode);
  return ESP_OK;
}

static void read_battery_level(void) {
  if (state == READY && battery_handle) {
    esp_ble_gattc_read_char(client, connection, battery_handle, steam_auth);
  }
}

static void discover_battery(void) {
  esp_bt_uuid_t uuid = {.len = ESP_UUID_LEN_16, .uuid.uuid16 = 0x180f};
  esp_gattc_service_elem_t service;
  esp_gattc_char_elem_t level;
  uint16_t count = 1;
  if (esp_ble_gattc_get_service(client, connection, &uuid, &service, &count, 0) != ESP_GATT_OK ||
      !count) return;
  uuid.uuid.uuid16 = 0x2a19;
  count = 1;
  if (esp_ble_gattc_get_char_by_uuid(client, connection, service.start_handle, service.end_handle,
                                    uuid, &level, &count) != ESP_GATT_OK || !count ||
      !(level.properties & ESP_GATT_CHAR_PROP_BIT_READ)) return;
  battery_handle = level.char_handle;
  read_battery_level();
}

static bool valid_jingle(const uint8_t *notes, size_t size) {
  if (!size || size > STEAM_JINGLE_TRACK_BYTES || size % 3) return false;
  unsigned total = 0;
  bool pitched = false;
  for (size_t i = 0; i < size; i += 3) {
    const unsigned pitch = notes[i];
    const unsigned duration = read16(notes + i + 1);
    if ((pitch && (pitch < JINGLE_MIN_PITCH || pitch > JINGLE_MAX_PITCH)) || duration < 50 || duration > 4000) return false;
    pitched |= pitch != 0;
    total += duration;
  }
  return pitched && total <= STEAM_JINGLE_MAX_MS;
}

static bool decode_jingle(jingle_t *score, const uint8_t *notes, size_t size) {
  if (!size || size > STEAM_JINGLE_MAX_BYTES) return false;
  size_t left_size = size;
  size_t right_size = 0;
  if (notes[0] == 0xff) {
    if (size < 3) return false;
    left_size = read16(notes + 1);
    notes += 3;
    size -= 3;
    if (left_size >= size) return false;
    right_size = size - left_size;
  }
  if (!valid_jingle(notes, left_size) ||
      (right_size && !valid_jingle(notes + left_size, right_size))) return false;

  memset(score, 0, sizeof(*score));
  score->tracks[LEFT_PAD].length = left_size;
  memcpy(score->tracks[LEFT_PAD].notes, notes, left_size);
  score->tracks[RIGHT_PAD].length = right_size;
  memcpy(score->tracks[RIGHT_PAD].notes, notes + left_size, right_size);
  return true;
}

static void load_jingle(void) {
  jingle_t score = default_jingle;
  nvs_handle_t handle;
  if (nvs_open("steam_chime", NVS_READONLY, &handle) == ESP_OK) {
    uint8_t tuning[STEAM_CHIME_TUNING_SIZE];
    size_t tuning_size = sizeof(tuning);
    if (nvs_get_blob(handle, "tuning", tuning, &tuning_size) == ESP_OK &&
        tuning_size == sizeof(tuning) && valid_tuning(tuning)) {
      portENTER_CRITICAL(&tuning_lock);
      memcpy(chime_tuning, tuning, sizeof(chime_tuning));
      portEXIT_CRITICAL(&tuning_lock);
    }
    uint8_t autoplay;
    if (nvs_get_u8(handle, "autoplay", &autoplay) == ESP_OK) jingle_autoplay = autoplay != 0;
    uint8_t notes[STEAM_JINGLE_MAX_BYTES];
    size_t size = sizeof(notes);
    if (nvs_get_blob(handle, "score", notes, &size) == ESP_OK && decode_jingle(&score, notes, size)) {
      jingle_custom = true;
    }
    nvs_close(handle);
  }
  xQueueOverwrite(saved_jingle, &score);
}

bool steam_jingle_autoplay(void) { return jingle_autoplay; }
bool steam_jingle_custom(void) { return jingle_custom; }

esp_err_t steam_jingle_set_autoplay(bool enabled) {
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  result = nvs_set_u8(handle, "autoplay", enabled);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) jingle_autoplay = enabled;
  return result;
}

esp_err_t steam_jingle_save(const uint8_t *notes, size_t size) {
  if (!saved_jingle) return ESP_ERR_INVALID_STATE;
  jingle_t score = default_jingle;
  if (size && !decode_jingle(&score, notes, size)) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  result = size ? nvs_set_blob(handle, "score", notes, size) : nvs_erase_key(handle, "score");
  if (!size && result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    xQueueOverwrite(saved_jingle, &score);
    jingle_custom = size != 0;
  }
  return result;
}

enum {
  JINGLE_SWEEP_NOTE_MS = 160,
  JINGLE_SWEEP_NOTES = JINGLE_MAX_PITCH - JINGLE_MIN_PITCH + 1,
  JINGLE_SWEEP_RIGHT_DELAY_MS = JINGLE_SWEEP_NOTES * JINGLE_SWEEP_NOTE_MS + 500,
};
_Static_assert((JINGLE_SWEEP_NOTES + 1) * 3 <= STEAM_JINGLE_TRACK_BYTES, "Pitch sweep exceeds track capacity");

static esp_err_t queue_jingle_preview(const uint8_t *tuning, bool sweep) {
  if (!valid_tuning(tuning)) return ESP_ERR_INVALID_ARG;
  if (state != READY || !pending_jingle || !jingle_worker) return ESP_ERR_INVALID_STATE;
  jingle_request_t request = {.link = link_generation};
  if (sweep) {
    jingle_track_t *right = &request.score.tracks[RIGHT_PAD];
    // Start the right track with a rest covering the left sweep and the pause.
    right->notes[1] = JINGLE_SWEEP_RIGHT_DELAY_MS & 0xff;
    right->notes[2] = JINGLE_SWEEP_RIGHT_DELAY_MS >> 8;
    right->length = 3;
    for (unsigned pad = 0; pad < PAD_COUNT; ++pad) {
      jingle_track_t *track = &request.score.tracks[pad];
      for (unsigned pitch = JINGLE_MIN_PITCH; pitch <= JINGLE_MAX_PITCH; ++pitch) {
        track->notes[track->length++] = pitch;
        track->notes[track->length++] = JINGLE_SWEEP_NOTE_MS & 0xff;
        track->notes[track->length++] = JINGLE_SWEEP_NOTE_MS >> 8;
      }
    }
  } else if (xQueuePeek(saved_jingle, &request.score, 0) != pdTRUE) {
    return ESP_ERR_INVALID_STATE;
  }
  memcpy(request.tuning, tuning, sizeof(request.tuning));
  if (sweep) request.tuning[0] = 100;
  xQueueOverwrite(pending_jingle, &request);
  xTaskNotifyGive(jingle_worker);
  return ESP_OK;
}

esp_err_t steam_jingle_preview(const uint8_t *tuning) {
  return queue_jingle_preview(tuning, false);
}

esp_err_t steam_jingle_sweep(const uint8_t *tuning) {
  return queue_jingle_preview(tuning, true);
}

esp_err_t steam_jingle_play(void) {
  uint8_t tuning[STEAM_CHIME_TUNING_SIZE];
  steam_jingle_get_tuning(tuning);
  return steam_jingle_preview(tuning);
}

static unsigned tuned_time(unsigned time, unsigned tempo) {
  return (100 * time + tempo / 2) / tempo;
}

static esp_err_t play_note(unsigned pad, unsigned pitch, unsigned duration,
                           const uint8_t *tuning) {
  if (!pitch) return ESP_OK;
  const unsigned semitones = pitch - JINGLE_MIN_PITCH;
  const unsigned octave_scale = 1U << (semitones / 12);
  const unsigned period = (half_period_us[semitones % 12] + octave_scale / 2) / octave_scale;
  const unsigned cycle_us = 2 * period;
  const unsigned duration_us = duration * 1000;
  if (duration_us < cycle_us) return ESP_OK;
  const unsigned gap = tuning[3] < duration / 2 ? tuning[3] : duration / 2;
  unsigned cycles = (duration_us - gap * 1000) / cycle_us;
  // Short bass notes may need some of the configured gap to fit one cycle.
  if (!cycles) cycles = 1;
  uint8_t command[] = {0x8f, 8, pad, period, period >> 8, period, period >> 8,
                       cycles, cycles >> 8, (uint8_t)((int)tuning[1 + pad] - 24)};
  return feature(command, sizeof(command));
}

static void play_score(const jingle_request_t *request) {
  const TickType_t start = xTaskGetTickCount();
  unsigned index[PAD_COUNT] = {0};
  unsigned due[PAD_COUNT] = {0};
  while (state == READY && link_generation == request->link) {
    // Drain the next note onset across both tracks on one shared clock.
    unsigned next = UINT_MAX;
    for (unsigned pad = 0; pad < PAD_COUNT; ++pad) {
      const jingle_track_t *track = &request->score.tracks[pad];
      if (index[pad] < track->length && due[pad] < next) next = due[pad];
    }
    const bool finished = next == UINT_MAX;
    if (finished) next = due[LEFT_PAD] > due[RIGHT_PAD] ? due[LEFT_PAD] : due[RIGHT_PAD];
    const TickType_t elapsed = xTaskGetTickCount() - start;
    const TickType_t target = pdMS_TO_TICKS(tuned_time(next, request->tuning[0]));
    if (target > elapsed) vTaskDelay(target - elapsed);
    if (finished || state != READY || link_generation != request->link) return;

    for (unsigned pad = 0; pad < PAD_COUNT; ++pad) {
      const jingle_track_t *track = &request->score.tracks[pad];
      if (index[pad] >= track->length || due[pad] != next) continue;
      const uint8_t *note = track->notes + index[pad];
      const unsigned duration = read16(note + 1);
      const unsigned tuned_duration = tuned_time(next + duration, request->tuning[0]) -
                                      tuned_time(next, request->tuning[0]);
      if (play_note(pad, note[0], tuned_duration, request->tuning) != ESP_OK) return;
      due[pad] += duration;
      index[pad] += 3;
    }
  }
}

bool steam_event_cue(unsigned event) {
  if (!(cue_flags & event)) return true;
  if (state != READY || jingle_playing || !pending_cue || !jingle_worker) return false;
  static TickType_t last_cue;
  const TickType_t now = xTaskGetTickCount();
  if (now - last_cue < pdMS_TO_TICKS(100)) return false;
  const cue_request_t cue = {.event = event, .link = link_generation};
  if (xQueueSend(pending_cue, &cue, 0) != pdTRUE) return false;
  last_cue = now;
  xTaskNotifyGive(jingle_worker);
  return true;
}

static void prepare_cue(jingle_request_t *request, const cue_request_t *cue) {
  const unsigned event = cue->event;
  const unsigned pitch = event == STEAM_CUE_READY ? 69 : event == STEAM_CUE_MACRO ? 62 :
                         event == STEAM_CUE_MODE ? 66 : 72;
  memset(request, 0, sizeof(*request));
  request->link = cue->link;
  request->tuning[0] = 100;
  request->tuning[1] = request->tuning[2] = 21;
  request->tuning[3] = 5;
  jingle_track_t *track = &request->score.tracks[event == STEAM_CUE_MODE ? RIGHT_PAD : LEFT_PAD];
  track->notes[0] = pitch;
  track->notes[1] = 25;
  track->length = 3;
  if (event == STEAM_CUE_MACRO || event == STEAM_CUE_READY) {
    track->notes[3] = pitch + 5;
    track->notes[4] = 30;
    track->length = 6;
  }
}

void steam_get_qol(uint8_t config[2]) {
  config[0] = coast_units;
  config[1] = cue_flags;
}

esp_err_t steam_set_qol(const uint8_t config[2]) {
  if (config[0] > 150 || config[1] > 31) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  result = nvs_set_blob(handle, "qol", config, 2);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    coast_units = config[0];
    cue_flags = config[1];
  }
  return result;
}

esp_err_t steam_zero_gyro(void) {
  const TickType_t now = xTaskGetTickCount();
  portENTER_CRITICAL(&telemetry_lock);
  const bool fresh = state == READY && (telemetry.chunks & 0x800) &&
                     now - gyro_sample_at <= pdMS_TO_TICKS(80);
  if (fresh) {
    gyro_yaw_zero = telemetry.gyro[2];
    gyro_pitch_zero = telemetry.gyro[0];
  }
  portEXIT_CRITICAL(&telemetry_lock);
  return fresh ? ESP_OK : ESP_ERR_INVALID_STATE;
}

static void play_jingles(void *unused) {
  (void)unused;
  jingle_request_t request;
  for (;;) {
    ulTaskNotifyTake(pdFALSE, portMAX_DELAY);
    if (xQueueReceive(pending_jingle, &request, 0) != pdTRUE) {
      cue_request_t cue;
      if (!pending_cue || xQueueReceive(pending_cue, &cue, 0) != pdTRUE) continue;
      prepare_cue(&request, &cue);
    }
    jingle_playing = true;
    play_score(&request);
    jingle_playing = false;
  }
}

esp_err_t steam_pulse(unsigned pad) {
  if (state != READY || pad > 1 || jingle_playing) return ESP_ERR_INVALID_STATE;
  // Valve pad command: 500 us on, 500 us off, 30 repeats, neutral gain.
  uint8_t command[] = {0x8f, 8, pad, 0xf4, 1, 0xf4, 1, 30, 0, 0};
  return feature(command, sizeof(command));
}

void steam_profile_cue(unsigned profile) {
  if (!(cue_flags & STEAM_CUE_PROFILE) || state != READY || jingle_playing || profile >= STEAM_PROFILE_COUNT) return;
  // Left/right combined with a short/long pulse gives four recognizable signals.
  const uint8_t pad = profile & 1;
  const uint8_t repeats = profile & 2 ? 105 : 35;
  uint8_t command[] = {0x8f, 8, pad, 0xf4, 1, 0xf4, 1, repeats, 0, 0};
  feature(command, sizeof(command));
}

void steam_enable_rumble(bool enabled) {
  forward_rumble = enabled;
}

bool steam_rumble_enabled(void) {
  return forward_rumble;
}

static esp_err_t pulse_pad(unsigned pad, unsigned hz, unsigned duration) {
  const unsigned period = 500000 / hz;
  const unsigned cycles = (hz * duration + 999) / 1000;
  if (!cycles) return ESP_OK;
  uint8_t command[] = {0x8f, 8, pad, period, period >> 8, period, period >> 8,
                       cycles, cycles >> 8, 0};
  return feature(command, sizeof(command));
}

unsigned steam_rumble_gain(void) { return rumble_gain; }

esp_err_t steam_set_rumble_gain(unsigned gain) {
  if (gain > 100) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  result = nvs_set_u8(handle, "rumble_gain", gain);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) rumble_gain = gain;
  return result;
}

// Nintendo encodes two logarithmic frequency/amplitude bands per side.
static void play_hd_channel(unsigned pad, const uint8_t *data, unsigned gain) {
  if (!(data[0] | data[1] | data[2] | data[3])) return;
  const unsigned high_amplitude = data[1] >> 1;
  const unsigned low_amplitude = data[3] >= 0x40 ?
      (data[3] - 0x40) * 2 + (data[2] >> 7) : 0;
  const bool high = high_amplitude >= low_amplitude;
  const unsigned amplitude = high ? high_amplitude : low_amplitude > 127 ? 127 : low_amplitude;
  if (!amplitude) return;
  const unsigned index = high ? 96 + (((data[1] & 1) << 8) | data[0]) / 4 :
      64 + (data[2] & 127);
  unsigned hz = (unsigned)(10.0f * exp2f(index / 32.0f));
  if (hz < 80) hz = 80;
  if (hz > 650) hz = 650;
  const unsigned duration = 55 * amplitude * gain / (127 * 100);
  if (duration >= 3) pulse_pad(pad, hz, duration);
}

void steam_switch_rumble(const uint8_t *data, size_t size) {
  static TickType_t last;
  if (!forward_rumble || size < 9 || state != READY || jingle_playing || !rumble_gain) return;
  const TickType_t now = xTaskGetTickCount();
  if (now - last < pdMS_TO_TICKS(60)) return;
  last = now;
  play_hd_channel(0, data + 1, rumble_gain);
  play_hd_channel(1, data + 5, rumble_gain);
}

static void reset_link(steam_state_t next) {
  state = next;
  steam_hold_trackball(false);
  battery_handle = 0;
  motion_wire_mode = -1;
  portENTER_CRITICAL(&telemetry_lock);
  telemetry = (steam_telemetry_t){.battery_percent = -1, .battery_mv = -1};
  gyro_yaw_zero = gyro_pitch_zero = 0;
  portEXIT_CRITICAL(&telemetry_lock);
  open_after_scan = false;
  ++link_generation;
  input_handle = feature_handle = service_start = service_end = input_cccd = 0;
  setup_auth_retry = false;
  steam_auth = ESP_GATT_AUTH_REQ_NONE;
  buttons = 0;
  input_seen = false;
  previous_touch = 0;
  previous_radial_slot = -1;
  steering_centered = false;
  if (radial_clicks) xQueueReset(radial_clicks);
  previous_pad_buttons = 0;
  velocity_x = velocity_y = 0;
  lx = ly = px = py = rx = ry = 0;
  next_segment = 0;
  trackpad_position = 0x8080;
  const steam_frame_t report = {.input = {0,0,8,128,128,128,128}, .absolute_x = 128, .absolute_y = 128};
  xQueueOverwrite(frames, &report);
}

static void steam_error(const char *issue) {
  last_issue = issue;
  state = ERROR;
}

static void reject_link(const char *issue) {
  last_issue = issue;
  failed_step = setup_step;
  reset_link(ERROR);
  esp_ble_gattc_close(client, connection);
}

static bool load_peer(esp_bd_addr_t address) {
  nvs_handle_t handle;
  size_t size = sizeof(esp_bd_addr_t);
  esp_err_t result = nvs_open("steam_chime", NVS_READONLY, &handle);
  if (result == ESP_OK) {
    result = nvs_get_blob(handle, "peer", address, &size);
    nvs_close(handle);
  }
  if (result == ESP_ERR_NVS_NOT_FOUND) {
    memcpy(address, default_steam_peer, sizeof(default_steam_peer));
    return true;
  }
  return result == ESP_OK && size == sizeof(esp_bd_addr_t) &&
         memcmp(address, empty_steam_peer, sizeof(empty_steam_peer));
}

static bool save_peer(const esp_bd_addr_t address) {
  nvs_handle_t handle;
  if (nvs_open("steam_chime", NVS_READWRITE, &handle) != ESP_OK) return false;
  esp_err_t result = nvs_set_blob(handle, "peer", address, sizeof(esp_bd_addr_t));
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  return result == ESP_OK;
}

static esp_err_t open_peer(void) {
  last_issue = failed_step = "";
  disconnect_reason = gatt_error = -1;
  const esp_err_t result = esp_ble_gattc_open(client, peer, opening_type, true);
  if (result != ESP_OK) steam_error("ble_link");
  return result;
}

static void finish_scan_for_connection(void) {
  portENTER_CRITICAL(&scan_lock);
  const bool pending = open_after_scan;
  open_after_scan = false;
  portEXIT_CRITICAL(&scan_lock);
  if (pending) open_peer();
}

static esp_err_t stop_scan_for_connection(void) {
  const esp_err_t result = esp_ble_gap_stop_scanning();
  if (result != ESP_OK) {
    portENTER_CRITICAL(&scan_lock);
    open_after_scan = false;
    portEXIT_CRITICAL(&scan_lock);
    steam_error("scan_stop");
  }
  return result;
}

bool steam_saved_address(uint8_t address[6]) {
  portENTER_CRITICAL(&scan_lock);
  const bool known = peer_remembered;
  if (known) memcpy(address, remembered_peer, sizeof(remembered_peer));
  portEXIT_CRITICAL(&scan_lock);
  return known;
}

static void reconnect_task(void *unused) {
  (void)unused;
  esp_bd_addr_t paired;
  TickType_t last_battery_read = xTaskGetTickCount();
  TickType_t last_scan = 0;
  unsigned scan_delay_ms = 0;
  for (;;) {
    if (xQueueReceive(paired_peers, paired, pdMS_TO_TICKS(2500)) == pdTRUE) {
      xSemaphoreTake(peer_lock, portMAX_DELAY);
      esp_bd_addr_t persisted;
      if (peer_remembered && !memcmp(paired, remembered_peer, sizeof(paired)) &&
          (!load_peer(persisted) || memcmp(paired, persisted, sizeof(paired)))) save_peer(paired);
      xSemaphoreGive(peer_lock);
    } else if (state == READY) {
      scan_delay_ms = 0;
      if (motion_mode || motion_wire_mode >= 0 || gameplay_gyro_enabled()) {
        sync_motion_mode(motion_mode);
      }
      const TickType_t now = xTaskGetTickCount();
      const TickType_t elapsed = now - last_battery_read;
      const int input_age = steam_input_age();
      if (elapsed >= pdMS_TO_TICKS(120000) ||
          (elapsed >= pdMS_TO_TICKS(30000) && (input_age < 0 || input_age > 1000))) {
        last_battery_read = now;
        read_battery_level();
      }
    } else if (!reconnect_paused) {
      const TickType_t now = xTaskGetTickCount();
      if ((!scan_delay_ms || now - last_scan >= pdMS_TO_TICKS(scan_delay_ms)) &&
          start_scan(true, NULL, false) == ESP_OK) {
        last_scan = now;
        scan_delay_ms = !scan_delay_ms ? 5000 : scan_delay_ms < 30000 ? scan_delay_ms * 2 : 60000;
      }
    }
  }
}

bool steam_has_peer(void) { return peer_remembered; }
bool steam_reconnect_paused(void) { return reconnect_paused; }

void steam_pause_reconnect(bool paused) {
  reconnect_paused = paused;
}

esp_err_t steam_reconnect_now(void) {
  if (state == READY || (state == SCANNING && reconnect_scan)) return ESP_OK;
  return start_scan(true, NULL, false);
}

esp_err_t steam_forget_peer(void) {
  if (!peer_lock) return ESP_ERR_INVALID_STATE;
  xSemaphoreTake(peer_lock, portMAX_DELAY);
  portENTER_CRITICAL(&scan_lock);
  if (state == STARTING || state == CONNECTING || state == CONFIGURING) {
    portEXIT_CRITICAL(&scan_lock);
    xSemaphoreGive(peer_lock);
    return ESP_ERR_INVALID_STATE;
  }
  const bool known = peer_remembered;
  esp_bd_addr_t address;
  memcpy(address, remembered_peer, sizeof(address));
  peer_remembered = false;
  const bool scanning = state == SCANNING;
  const bool linked = state == READY;
  if (scanning) state = IDLE;
  portEXIT_CRITICAL(&scan_lock);
  // A stored empty address keeps automatic pairing disabled after a reboot.
  const esp_err_t result = save_peer(empty_steam_peer) ? ESP_OK : ESP_FAIL;
  if (result == ESP_OK) {
    if (known) esp_ble_remove_bond_device(address);
    if (linked) {
      reset_link(IDLE);
      esp_ble_gattc_close(client, connection);
    }
  } else {
    portENTER_CRITICAL(&scan_lock);
    peer_remembered = known;
    portEXIT_CRITICAL(&scan_lock);
  }
  if (scanning) esp_ble_gap_stop_scanning();
  xSemaphoreGive(peer_lock);
  return result;
}

static void remember_peer(void) {
  portENTER_CRITICAL(&scan_lock);
  memcpy(remembered_peer, peer, sizeof(remembered_peer));
  peer_remembered = true;
  portEXIT_CRITICAL(&scan_lock);
  if (paired_peers) xQueueOverwrite(paired_peers, peer);
}

static bool needs_encryption(esp_gatt_status_t status) {
  return status == ESP_GATT_INSUF_AUTHENTICATION || status == ESP_GATT_INSUF_ENCRYPTION ||
         status == ESP_GATT_INSUF_KEY_SIZE;
}

static esp_err_t subscribe_input(void) {
  uint8_t enable[2] = {1, 0};
  return esp_ble_gattc_write_char_descr(client, connection, input_cccd, sizeof(enable),
                                       enable, ESP_GATT_WRITE_TYPE_RSP, steam_auth);
}

static esp_err_t enable_valve_mode(void) {
  // The setup message is a complete single BLE segment with a three-byte payload.
  uint8_t mode[] = {0xc0, 0x87, 3, 8, 7, 0};
  return esp_ble_gattc_write_char(client, connection, feature_handle, sizeof(mode),
                                 mode, ESP_GATT_WRITE_TYPE_RSP, steam_auth);
}

static bool retry_secure_write(esp_gatt_status_t status, esp_err_t (*write)(void)) {
  if (setup_auth_retry || !needs_encryption(status)) return false;
  setup_auth_retry = true;
  steam_auth = ESP_GATT_AUTH_REQ_NO_MITM;
  return write() == ESP_OK;
}

static void gatt_event(esp_gattc_cb_event_t event, esp_gatt_if_t interface,
                       esp_ble_gattc_cb_param_t *param) {
  switch (event) {
    case ESP_GATTC_REG_EVT:
      if (param->reg.status == ESP_GATT_OK) {
        client = interface;
        state = IDLE;
      } else steam_error("client_registration");
      break;
    case ESP_GATTC_OPEN_EVT:
      if (param->open.status != ESP_GATT_OK) {
        last_issue = "ble_link";
        failed_step = "ble_link";
        gatt_error = param->open.status;
        reset_link(ERROR);
        break;
      }
      connection = param->open.conn_id;
      setup_step = "mtu";
      state = CONFIGURING;
      if (esp_ble_gattc_send_mtu_req(client, connection) != ESP_OK) reject_link("mtu");
      break;
    case ESP_GATTC_CFG_MTU_EVT: {
      setup_step = "valve_service";
      esp_bt_uuid_t uuid = valve_service;
      if (esp_ble_gattc_search_service(client, connection, &uuid) != ESP_OK) reject_link("valve_service");
      break;
    }
    case ESP_GATTC_SEARCH_RES_EVT:
      service_start = param->search_res.start_handle;
      service_end = param->search_res.end_handle;
      break;
    case ESP_GATTC_SEARCH_CMPL_EVT: {
      esp_gattc_char_elem_t chars[8];
      uint16_t count = sizeof(chars) / sizeof(chars[0]);
      if (param->search_cmpl.status != ESP_GATT_OK || !service_start ||
          esp_ble_gattc_get_all_char(client, connection, service_start, service_end,
                                    chars, &count, 0) != ESP_GATT_OK) {
        reject_link("valve_service");
        break;
      }
      for (unsigned i = 0; i < count; ++i) {
        esp_bt_uuid_t uuid = valve_service;
        if (chars[i].uuid.len != ESP_UUID_LEN_128) continue;
        uuid.uuid.uuid128[12] = chars[i].uuid.uuid.uuid128[12];
        if (memcmp(uuid.uuid.uuid128, chars[i].uuid.uuid.uuid128, 16)) continue;
        if (uuid.uuid.uuid128[12] == 0x34 && (chars[i].properties & ESP_GATT_CHAR_PROP_BIT_WRITE)) {
          feature_handle = chars[i].char_handle;
        } else if (uuid.uuid.uuid128[12] == 0x33 && (chars[i].properties & ESP_GATT_CHAR_PROP_BIT_NOTIFY)) {
          input_handle = chars[i].char_handle;
        }
      }
      setup_step = "register_input";
      if (!input_handle || !feature_handle ||
          esp_ble_gattc_register_for_notify(client, peer, input_handle) != ESP_OK) reject_link("notifications");
      break;
    }
    case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
      if (state != CONFIGURING || param->reg_for_notify.handle != input_handle) break;
      esp_bt_uuid_t cccd = {.len = ESP_UUID_LEN_16, .uuid.uuid16 = 0x2902};
      esp_gattc_descr_elem_t descriptor;
      uint16_t count = 1;
      if (param->reg_for_notify.status != ESP_GATT_OK) {
        gatt_error = param->reg_for_notify.status;
        reject_link("notifications");
        break;
      }
      if (esp_ble_gattc_get_descr_by_char_handle(client, connection, input_handle,
                                               cccd, &descriptor, &count) != ESP_OK || !count) {
        reject_link("notifications");
        break;
      }
      input_cccd = descriptor.handle;
      setup_step = "subscribe_input";
      setup_auth_retry = false;
      if (subscribe_input() != ESP_OK) reject_link("notifications");
      break;
    }
    case ESP_GATTC_WRITE_DESCR_EVT:
      if (state != CONFIGURING || param->write.conn_id != connection ||
          param->write.handle != input_cccd) break;
      if (param->write.status != ESP_GATT_OK) {
        gatt_error = param->write.status;
        if (!retry_secure_write(param->write.status, subscribe_input)) reject_link("notifications");
        break;
      }
      setup_step = "valve_mode";
      setup_auth_retry = false;
      if (enable_valve_mode() != ESP_OK) reject_link("valve_mode");
      break;
    case ESP_GATTC_WRITE_CHAR_EVT:
      if (state != CONFIGURING || param->write.conn_id != connection ||
          param->write.handle != feature_handle) break;
      if (param->write.status != ESP_GATT_OK) {
        gatt_error = param->write.status;
        if (!retry_secure_write(param->write.status, enable_valve_mode)) reject_link("valve_mode");
        break;
      }
      remember_peer();
      last_issue = failed_step = "";
      gatt_error = disconnect_reason = -1;
      state = READY;
      // BLE units are 1.25 ms for interval and 10 ms for supervision timeout.
      esp_ble_conn_update_params_t timing = {.min_int = 6, .max_int = 12, .latency = 0, .timeout = 400};
      memcpy(timing.bda, peer, sizeof(timing.bda));
      esp_ble_gap_update_conn_params(&timing);
      if (motion_mode || gameplay_gyro_enabled()) {
        sync_motion_mode(motion_mode);
      }
      discover_battery();
      if (jingle_autoplay) steam_jingle_play();
      break;
    case ESP_GATTC_READ_CHAR_EVT:
      if (state == READY && battery_handle && param->read.conn_id == connection &&
          param->read.handle == battery_handle && param->read.status == ESP_GATT_OK &&
          param->read.value_len == 1 && param->read.value[0] <= 100) {
        const TickType_t now = xTaskGetTickCount();
        portENTER_CRITICAL(&telemetry_lock);
        telemetry.battery_percent = param->read.value[0];
        battery_percent_at = now;
        portEXIT_CRITICAL(&telemetry_lock);
      }
      break;
    case ESP_GATTC_NOTIFY_EVT:
      if (state == READY && param->notify.handle == input_handle) {
        notification(param->notify.value, param->notify.value_len);
      }
      break;
    case ESP_GATTC_DISCONNECT_EVT:
      disconnect_reason = param->disconnect.reason;
      if (state == CONFIGURING || state == CONNECTING) {
        last_issue = "link_dropped";
        failed_step = state == CONNECTING ? "ble_link" : setup_step;
      }
      reset_link(state == ERROR ? ERROR : IDLE);
      break;
    default:
      break;
  }
}

static bool is_steam_name(const uint8_t *name, size_t length) {
  return name && ((length == 15 && !memcmp(name, "SteamController", 15)) ||
                  (length == 16 && !memcmp(name, "Steam Controller", 16)));
}

// Called with scan_lock held. Keep the strongest entries when the list fills.
static void remember_advertisement(const uint8_t *address, int rssi,
                                   const uint8_t *name, size_t length, esp_ble_addr_type_t address_type,
                                   esp_ble_evt_type_t event_type, TickType_t now) {
  size_t index = scan_count;
  size_t weakest = 0;
  for (size_t i = 0; i < scan_count; ++i) {
    if (!memcmp(scan_devices[i].address, address, 6)) {
      index = i;
      break;
    }
    if (scan_devices[i].rssi < scan_devices[weakest].rssi) weakest = i;
  }
  if (index == scan_count) {
    if (scan_count == STEAM_SCAN_LIMIT) {
      if (rssi <= scan_devices[weakest].rssi) return;
      index = weakest;
    } else {
      ++scan_count;
    }
    memset(&scan_devices[index], 0, sizeof(scan_devices[index]));
    scan_links[index] = (scan_link_t){0};
    memcpy(scan_devices[index].address, address, 6);
  }
  steam_scan_device_t *device = &scan_devices[index];
  const bool named_controller = is_steam_name(name, length);
  if (event_type != ESP_BLE_EVT_SCAN_RSP || named_controller) {
    scan_links[index] = (scan_link_t){
      .type = address_type,
      .seen_at = now,
      .connectable = event_type == ESP_BLE_EVT_CONN_ADV || event_type == ESP_BLE_EVT_CONN_DIR_ADV ||
                     (event_type == ESP_BLE_EVT_SCAN_RSP && named_controller),
    };
  }
  if (rssi >= -127 && rssi <= 20) device->rssi = rssi;
  else device->rssi = -127;
  if (name && length) {
    if (length >= sizeof(device->name)) length = sizeof(device->name) - 1;
    memcpy(device->name, name, length);
    device->name[length] = 0;
  }
}

static esp_err_t set_scan_params(bool directed) {
  using_directed_scan = directed;
  esp_ble_scan_params_t scan = {
    .scan_type = BLE_SCAN_TYPE_ACTIVE,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .scan_filter_policy = directed ? BLE_SCAN_FILTER_ALLOW_UND_RPA_DIR : BLE_SCAN_FILTER_ALLOW_ALL,
    .scan_interval = 0x70,
    .scan_window = 0x32,
    .scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE,
  };
  return esp_ble_gap_set_scan_params(&scan);
}

static esp_err_t scan_failure(const char *issue, esp_err_t result) {
  if (state != SCANNING) return result;
  // Some classic ESP32 controller builds reject the extended filter at
  // parameter setup or when scanning starts. Keep the saved peer and retry.
  if (using_directed_scan) {
    directed_scan_unsupported = true;
    result = set_scan_params(false);
    if (result == ESP_OK) return ESP_OK;
    issue = "scan_setup";
  }
  failed_step = "";
  disconnect_reason = gatt_error = -1;
  steam_error(issue);
  return result;
}

static void gap_event(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
      if (state != SCANNING) break;
      if (param->scan_param_cmpl.status != ESP_BT_STATUS_SUCCESS) {
        scan_failure("scan_setup", ESP_FAIL);
      } else {
        const esp_err_t result = esp_ble_gap_start_scanning(reconnect_scan ? 5 : 20);
        if (result != ESP_OK) scan_failure("scan_start", result);
      }
      break;
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
      if (param->scan_start_cmpl.status != ESP_BT_STATUS_SUCCESS) scan_failure("scan_start", ESP_FAIL);
      break;
    case ESP_GAP_BLE_SCAN_STOP_COMPLETE_EVT:
      if (param->scan_stop_cmpl.status != ESP_BT_STATUS_SUCCESS) {
        // Natural scan completion may already have submitted the open.
        portENTER_CRITICAL(&scan_lock);
        const bool pending = open_after_scan;
        open_after_scan = false;
        portEXIT_CRITICAL(&scan_lock);
        if (pending) steam_error("scan_stop");
      } else finish_scan_for_connection();
      break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT: {
      if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT) {
        portENTER_CRITICAL(&scan_lock);
        if (state != SCANNING) {
          portEXIT_CRITICAL(&scan_lock);
          finish_scan_for_connection();
          break;
        }
        const bool extend = extend_manual_scan;
        extend_manual_scan = false;
        if (!extend) {
          if (!browse_scan) last_issue = advertisements ? "no_match" : "no_advertisements";
          state = reconnect_scan || browse_scan ? IDLE : NOT_FOUND;
        }
        portEXIT_CRITICAL(&scan_lock);
        if (extend && esp_ble_gap_start_scanning(20) != ESP_OK) scan_failure("scan_start", ESP_FAIL);
        break;
      }
      if (state != SCANNING || param->scan_rst.search_evt != ESP_GAP_SEARCH_INQ_RES_EVT) break;
      uint8_t length;
      const uint8_t *name = esp_ble_resolve_adv_data(param->scan_rst.ble_adv,
                                                   ESP_BLE_AD_TYPE_NAME_CMPL, &length);
      if (!name) {
        name = esp_ble_resolve_adv_data(param->scan_rst.ble_adv, ESP_BLE_AD_TYPE_NAME_SHORT, &length);
      }
      const bool steam_name = is_steam_name(name, name ? length : 0);
      const TickType_t now = xTaskGetTickCount();
      portENTER_CRITICAL(&scan_lock);
      if (state != SCANNING) {
        portEXIT_CRITICAL(&scan_lock);
        break;
      }
      ++advertisements;
      if (browse_scan) {
        remember_advertisement(param->scan_rst.bda, param->scan_rst.rssi, name, name ? length : 0,
                               param->scan_rst.ble_addr_type, param->scan_rst.ble_evt_type, now);
        portEXIT_CRITICAL(&scan_lock);
        break;
      }
      const bool saved_match = reconnect_scan &&
          !memcmp(remembered_peer, param->scan_rst.bda, sizeof(remembered_peer));
      const esp_ble_evt_type_t adv_type = param->scan_rst.ble_evt_type;
      const bool connectable = adv_type == ESP_BLE_EVT_CONN_ADV ||
          adv_type == ESP_BLE_EVT_CONN_DIR_ADV || adv_type == ESP_BLE_EVT_SCAN_RSP;
      const bool match = connectable && (reconnect_scan ? saved_match : manual_target ?
          !memcmp(manual_peer, param->scan_rst.bda, sizeof(manual_peer)) : steam_name);
      if (match) {
        last_issue = "";
        match_rssi = param->scan_rst.rssi;
        memcpy(peer, param->scan_rst.bda, sizeof(peer));
        opening_type = param->scan_rst.ble_addr_type;
        open_after_scan = true;
        state = CONNECTING;
      }
      portEXIT_CRITICAL(&scan_lock);
      if (match) stop_scan_for_connection();
      break;
    }
    case ESP_GAP_BLE_SEC_REQ_EVT:
      esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr,
          (state == CONNECTING || state == CONFIGURING || state == READY) &&
          !memcmp(peer, param->ble_security.ble_req.bd_addr, sizeof(peer)));
      break;
    default:
      break;
  }
}

void steam_init(void) {
  nvs_handle_t handle;
  if (nvs_open("steam_chime", NVS_READONLY, &handle) == ESP_OK) {
    uint8_t qol[2];
    size_t qol_size = sizeof(qol);
    if (nvs_get_blob(handle, "qol", qol, &qol_size) == ESP_OK && qol_size == sizeof(qol) &&
        qol[0] <= 150 && qol[1] <= 31) {
      coast_units = qol[0];
      cue_flags = qol[1];
    }
    uint8_t aim[2];
    size_t aim_size = sizeof(aim);
    if (nvs_get_blob(handle, "gyro_aim", aim, &aim_size) == ESP_OK && aim_size == sizeof(aim) &&
        (aim[0] == 0 || (aim[0] >= 25 && aim[0] <= 200)) && aim[1] <= 3) {
      memcpy(gyro_aim_settings, aim, sizeof(aim));
    }
    uint8_t gain;
    if (nvs_get_u8(handle, "rumble_gain", &gain) == ESP_OK && gain <= 100) rumble_gain = gain;
    uint8_t profile;
    if (nvs_get_u8(handle, "profile", &profile) == ESP_OK && profile < STEAM_PROFILE_COUNT) {
      active_profile = profile;
    }
    nvs_close(handle);
  }
  load_map(active_profile);
  frames = xQueueCreate(1, sizeof(steam_frame_t));
  radial_clicks = xQueueCreate(1, sizeof(uint8_t));
  if (!frames || !radial_clicks || esp_ble_gap_register_callback(gap_event) != ESP_OK ||
      esp_ble_gattc_register_callback(gatt_event) != ESP_OK) {
    steam_error("initialization");
    return;
  }
  saved_jingle = xQueueCreate(1, sizeof(jingle_t));
  pending_jingle = xQueueCreate(1, sizeof(jingle_request_t));
  pending_cue = xQueueCreate(1, sizeof(cue_request_t));
  if (saved_jingle && pending_jingle) {
    load_jingle();
    if (xTaskCreate(play_jingles, "steam_chime", 3072, NULL, 4, &jingle_worker) != pdPASS) {
      vQueueDelete(pending_jingle);
      pending_jingle = NULL;
    }
  } else if (pending_jingle) {
    vQueueDelete(pending_jingle);
    pending_jingle = NULL;
  }
  uint8_t auth = ESP_LE_AUTH_BOND;
  uint8_t io = ESP_IO_CAP_NONE;
  uint8_t keys = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
  esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth, sizeof(auth));
  esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &io, sizeof(io));
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &keys, sizeof(keys));
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &keys, sizeof(keys));
  // Install this firmware's default once. Keep later choices and Forget across upgrades.
  nvs_handle_t peer_config;
  if (nvs_open("steam_chime", NVS_READWRITE, &peer_config) == ESP_OK) {
    esp_bd_addr_t applied;
    size_t length = sizeof(applied);
    if (nvs_get_blob(peer_config, "fw_peer", applied, &length) != ESP_OK ||
        length != sizeof(applied) || memcmp(applied, default_steam_peer, sizeof(applied))) {
      if (nvs_set_blob(peer_config, "peer", default_steam_peer, sizeof(default_steam_peer)) == ESP_OK &&
          nvs_set_blob(peer_config, "fw_peer", default_steam_peer, sizeof(default_steam_peer)) == ESP_OK) {
        nvs_commit(peer_config);
      }
    }
    nvs_close(peer_config);
  }
  peer_remembered = load_peer(remembered_peer);
  peer_lock = xSemaphoreCreateMutex();
  if (peer_lock) paired_peers = xQueueCreate(1, sizeof(esp_bd_addr_t));
  if (paired_peers && xTaskCreate(reconnect_task, "steam_reconnect", 3072, NULL, 3, NULL) != pdPASS) {
    vQueueDelete(paired_peers);
    paired_peers = NULL;
  }
  if (esp_ble_gattc_app_register(0) != ESP_OK) steam_error("client_registration");
}

static esp_err_t start_scan(bool reconnect, const uint8_t *address, bool browse) {
  portENTER_CRITICAL(&scan_lock);
  if (!reconnect && state == SCANNING) {
    if (browse) scan_count = 0;
    browse_scan = browse;
    // Apply the new target immediately, with a full pairing window after this scan.
    manual_target = address != NULL;
    if (address) memcpy(manual_peer, address, sizeof(manual_peer));
    reconnect_scan = false;
    extend_manual_scan = true;
    advertisements = 0;
    match_rssi = 127;
    portEXIT_CRITICAL(&scan_lock);
    return ESP_OK;
  }
  if (client == ESP_GATT_IF_NONE || (state != IDLE && state != ERROR && state != NOT_FOUND) ||
      (reconnect && !peer_remembered)) {
    portEXIT_CRITICAL(&scan_lock);
    return ESP_ERR_INVALID_STATE;
  }
  reconnect_scan = reconnect;
  browse_scan = browse;
  if (browse) scan_count = 0;
  manual_target = address != NULL;
  if (address) memcpy(manual_peer, address, sizeof(manual_peer));
  extend_manual_scan = false;
  advertisements = 0;
  match_rssi = 127;
  state = SCANNING;
  portEXIT_CRITICAL(&scan_lock);

  const esp_err_t result = set_scan_params(reconnect && !directed_scan_unsupported);
  return result == ESP_OK ? result : scan_failure("scan_setup", result);
}

esp_err_t steam_pair(const uint8_t *address) {
  if (!address) return start_scan(false, NULL, false);
  if (!peer_lock) return ESP_ERR_INVALID_STATE;
  xSemaphoreTake(peer_lock, portMAX_DELAY);
  portENTER_CRITICAL(&scan_lock);
  const bool can_pair = client != ESP_GATT_IF_NONE &&
      (state == IDLE || state == ERROR || state == NOT_FOUND || state == SCANNING);
  const bool changed = !peer_remembered || memcmp(remembered_peer, address, sizeof(remembered_peer));
  portEXIT_CRITICAL(&scan_lock);
  if (!can_pair) {
    xSemaphoreGive(peer_lock);
    return ESP_ERR_INVALID_STATE;
  }
  if (changed && !save_peer(address)) {
    xSemaphoreGive(peer_lock);
    return ESP_FAIL;
  }
  const TickType_t now = xTaskGetTickCount();
  portENTER_CRITICAL(&scan_lock);
  memcpy(remembered_peer, address, sizeof(remembered_peer));
  peer_remembered = true;
  bool cached = false;
  bool scanning = false;
  if (state == IDLE || state == ERROR || state == NOT_FOUND || state == SCANNING) {
    for (size_t i = 0; i < scan_count; ++i) {
      const scan_link_t *link = &scan_links[i];
      if (!link->connectable || now - link->seen_at > pdMS_TO_TICKS(30000) ||
          memcmp(scan_devices[i].address, address, sizeof(peer))) continue;
      memcpy(peer, address, sizeof(peer));
      opening_type = link->type;
      match_rssi = scan_devices[i].rssi;
      scanning = state == SCANNING;
      open_after_scan = scanning;
      state = CONNECTING;
      cached = true;
      break;
    }
  }
  portEXIT_CRITICAL(&scan_lock);
  xSemaphoreGive(peer_lock);
  if (cached) return scanning ? stop_scan_for_connection() : open_peer();
  return start_scan(false, address, false);
}

esp_err_t steam_scan_nearby(void) {
  return start_scan(false, NULL, true);
}

size_t steam_scan_results(steam_scan_device_t devices[STEAM_SCAN_LIMIT]) {
  portENTER_CRITICAL(&scan_lock);
  const size_t count = scan_count;
  memcpy(devices, scan_devices, count * sizeof(*devices));
  portEXIT_CRITICAL(&scan_lock);
  return count;
}

const char *steam_status(void) {
  static const char *const names[] = {"starting","idle","scanning","connecting","configuring","ready","error","not_found"};
  const steam_state_t current = state;
  if (current == SCANNING && browse_scan) return "discovering";
  return current == SCANNING && reconnect_scan ? "reconnecting" : names[current];
}

steam_diagnostics_t steam_diagnostics(void) {
  return (steam_diagnostics_t){
    .step = setup_step,
    .issue = last_issue,
    .advertisements = advertisements,
    .rssi = match_rssi,
    .failed_step = failed_step,
    .disconnect_reason = disconnect_reason,
    .gatt_error = gatt_error,
  };
}

static uint8_t add_gyro_axis(uint8_t stick, int raw, unsigned gain, bool invert) {
  const int noise_floor = 100;
  const int magnitude = abs(raw);
  if (magnitude <= noise_floor) return stick;
  const int delta = (magnitude - noise_floor) * (int)gain / 1600;
  const int value = stick + (((raw < 0) != invert) ? -delta : delta);
  return value < 0 ? 0 : value > 255 ? 255 : value;
}

static void apply_gyro_aim(uint8_t input[7], bool ready) {
  static bool soft_pull;
  static uint32_t previous_link;
  const uint32_t link = link_generation;
  if (!ready || link != previous_link || steam_profile() != SAN_ANDREAS_MODERN_PROFILE) {
    soft_pull = false;
    previous_link = link;
    return;
  }
  const TickType_t now = xTaskGetTickCount();
  portENTER_CRITICAL(&telemetry_lock);
  const uint8_t gain = gyro_aim_settings[0], invert = gyro_aim_settings[1];
  const uint8_t trigger = telemetry.triggers[0];
  const bool fresh = (telemetry.chunks & 0x820) == 0x820 &&
      now - gyro_sample_at <= pdMS_TO_TICKS(80);
  const int yaw = telemetry.gyro[2] - gyro_yaw_zero, pitch = telemetry.gyro[0] - gyro_pitch_zero;
  portEXIT_CRITICAL(&telemetry_lock);
  soft_pull = gain && fresh && trigger >= (soft_pull ? GYRO_PULL_OFF : GYRO_PULL_ON);
  if (soft_pull) {
    input[5] = add_gyro_axis(input[5], yaw, gain, invert & 1);
    input[6] = add_gyro_axis(input[6], pitch, gain, invert & 2);
  }
}

bool steam_read(uint8_t input[7]) {
  if (!frames) return false;
  bool ready = state == READY;
  static bool was_ready;
  if (!ready && !was_ready) return false;
  was_ready = ready;
  memcpy(input, neutral, sizeof(neutral));
  if (ready) {
    steam_frame_t report;
    if (xQueuePeek(frames, &report, 0) != pdTRUE) return true;
    memcpy(input, report.input, sizeof(report.input));
    uint8_t modes[3];
    const unsigned generation = effective_pad_modes(modes);
    if (report.right_mode != modes[1] || report.hold_generation != generation) {
      const bool direct = steam_input_age() >= 0 && steam_input_age() <= 100;
      input[5] = direct && (modes[1] == 0 || modes[1] == 3) ? report.absolute_x : 128;
      input[6] = direct && modes[1] == 0 ? report.absolute_y : 128;
    } else if (report.coasting) {
      const TickType_t elapsed = xTaskGetTickCount() - report.released_at;
      const unsigned x_speed = abs((int)input[5] - 128);
      const unsigned y_speed = abs((int)input[6] - 128);
      const unsigned peak = x_speed > y_speed ? x_speed : y_speed;
      const unsigned duration = pdMS_TO_TICKS(10U * coast_units * peak / 128);
      if (elapsed >= duration) {
        input[5] = input[6] = 128;
      } else {
        const int remaining = duration - elapsed;
        for (unsigned i = 5; i <= 6; ++i) {
          input[i] = 128 + ((int)input[i] - 128) * remaining / (int)duration;
        }
      }
    } else if ((modes[1] == 1 || modes[1] == STEAM_RIGHT_PAD_EDGE_SPIN) && steam_input_age() > 100) {
      input[5] = input[6] = 128;
    }
  }
  apply_gyro_aim(input, ready);
  return true;
}
