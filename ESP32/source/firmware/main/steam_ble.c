#include "steam_ble.h"

#include <string.h>
#include "esp_gap_ble_api.h"
#include "esp_gattc_api.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

typedef enum { STARTING, IDLE, SCANNING, CONNECTING, CONFIGURING, READY, ERROR } steam_state_t;
static volatile steam_state_t state;
static volatile bool forward_rumble;
static esp_gatt_if_t client = ESP_GATT_IF_NONE;
static uint16_t connection, service_start, service_end, input_handle, feature_handle;
static esp_bd_addr_t peer;
static QueueHandle_t frames;
static uint8_t segments[8 * 18], next_segment;
static uint32_t buttons;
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

static void emit_frame(void) {
  // Preserve the physical letter labels on the two controllers.
  static const uint8_t masks[8] = {128,64,32,16,1,2,8,4};
  uint8_t frame[7];
  memcpy(frame, neutral, sizeof(frame));
  for (unsigned bit = 0; bit < 8; ++bit) {
    if (buttons & (1U << bit)) frame[1] |= masks[bit];
  }
  if (buttons & 0x1000) frame[0] |= 1;
  if (buttons & 0x4000) frame[0] |= 2;
  if (buttons & 0x400000) frame[0] |= 4;
  if (buttons & 0x40000) frame[0] |= 8;
  if (buttons & 0x2000) frame[0] |= 16;
  int x = !!(buttons & 0x200) - !!(buttons & 0x400);
  int y = !!(buttons & 0x800) - !!(buttons & 0x100);
  if (!(buttons & 0xf00) && (buttons & 0x20000)) {
    x = (px > 9000) - (px < -9000);
    y = (py < -9000) - (py > 9000);
  }
  static const uint8_t hats[3][3] = {{7,0,1},{6,8,2},{5,4,3}};
  frame[2] = hats[y + 1][x + 1];
  frame[3] = axis(lx, false);
  frame[4] = axis(ly, true);
  if (buttons & 0x100000) {
    frame[5] = axis(rx, false);
    frame[6] = axis(ry, true);
  }
  xQueueOverwrite(frames, frame);
}

// The 2015 controller sends optional state chunks, retaining omitted fields.
static void parse_state(const uint8_t *data, size_t length) {
  if (length < 2 || (data[0] & 15) != 4) return;
  const uint16_t flags = read16(data) & 0xfff0;
  const uint8_t sizes[] = {3,2,3,4,4,4,6,6,16};
  size_t required = 2;
  for (unsigned i = 0; i < sizeof(sizes); ++i) {
    if (flags & (0x10U << i)) required += sizes[i];
  }
  if (length < required) return;
  size_t offset = 2;
  for (unsigned i = 0; i < sizeof(sizes); ++i) {
    if (!(flags & (0x10U << i))) continue;
    const uint8_t *chunk = data + offset;
    if (i == 0) buttons = chunk[0] | ((uint32_t)chunk[1] << 8) | ((uint32_t)chunk[2] << 16);
    if (i == 3) {
      lx = (int16_t)read16(chunk);
      ly = (int16_t)read16(chunk + 2);
    }
    if (i == 4) {
      px = (int16_t)read16(chunk);
      py = (int16_t)read16(chunk + 2);
    }
    if (i == 5) {
      rx = (int16_t)read16(chunk);
      ry = (int16_t)read16(chunk + 2);
    }
    offset += sizes[i];
  }
  emit_frame();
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
    parse_state(segments, index * 18 + length - 1);
    next_segment = 0;
  }
}

static esp_err_t feature(uint8_t *packet, size_t length) {
  if (!feature_handle) return ESP_ERR_INVALID_STATE;
  uint8_t report[19] = {0xc0};
  if (length > sizeof(report) - 1) return ESP_ERR_INVALID_SIZE;
  memcpy(report + 1, packet, length);
  return esp_ble_gattc_write_char(client, connection, feature_handle,
      sizeof(report), report, ESP_GATT_WRITE_TYPE_RSP, ESP_GATT_AUTH_REQ_NO_MITM);
}

esp_err_t steam_pulse(unsigned pad) {
  if (state != READY || pad > 1) return ESP_ERR_INVALID_STATE;
  // Valve pad command: 500 us on, 500 us off, 30 repeats, neutral gain.
  uint8_t command[] = {0x8f, 8, pad, 0xf4, 1, 0xf4, 1, 30, 0, 0};
  return feature(command, sizeof(command));
}

void steam_enable_rumble(bool enabled) {
  forward_rumble = enabled;
}

bool steam_rumble_enabled(void) {
  return forward_rumble;
}

static bool active_rumble(const uint8_t *channel) {
  // The canonical neutral packet is 00 01 40 40. Ignore empty fields too.
  return memcmp(channel, "\0\1\x40\x40", 4) && memcmp(channel, "\0\0\0\0", 4);
}

void steam_switch_rumble(const uint8_t *data, size_t size) {
  static TickType_t last;
  static unsigned next_pad;
  if (!forward_rumble || size < 9 || state != READY) return;
  const bool left = active_rumble(data + 1);
  const bool right = active_rumble(data + 5);
  const TickType_t now = xTaskGetTickCount();
  if ((!left && !right) || now - last < pdMS_TO_TICKS(90)) return;
  const unsigned pad = left && right ? next_pad : (right ? 1 : 0);
  if (steam_pulse(pad) == ESP_OK) {
    last = now;
    next_pad = pad ^ 1;
  }
}

static void reset_link(steam_state_t next) {
  state = next;
  input_handle = feature_handle = service_start = service_end = 0;
  buttons = 0;
  lx = ly = px = py = rx = ry = 0;
  next_segment = 0;
  xQueueOverwrite(frames, neutral);
}

static void reject_link(void) {
  reset_link(ERROR);
  esp_ble_gattc_close(client, connection);
}

static void gatt_event(esp_gattc_cb_event_t event, esp_gatt_if_t interface,
                       esp_ble_gattc_cb_param_t *param) {
  switch (event) {
    case ESP_GATTC_REG_EVT:
      if (param->reg.status == ESP_GATT_OK) {
        client = interface;
        state = IDLE;
      } else state = ERROR;
      break;
    case ESP_GATTC_OPEN_EVT:
      if (param->open.status != ESP_GATT_OK) {
        reset_link(ERROR);
        break;
      }
      connection = param->open.conn_id;
      state = CONFIGURING;
      if (esp_ble_gattc_send_mtu_req(client, connection) != ESP_OK) reject_link();
      break;
    case ESP_GATTC_CFG_MTU_EVT: {
      esp_bt_uuid_t uuid = valve_service;
      if (esp_ble_gattc_search_service(client, connection, &uuid) != ESP_OK) reject_link();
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
        reject_link();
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
      if (!input_handle || !feature_handle ||
          esp_ble_gattc_register_for_notify(client, peer, input_handle) != ESP_OK) reject_link();
      break;
    }
    case ESP_GATTC_REG_FOR_NOTIFY_EVT: {
      esp_bt_uuid_t cccd = {.len = ESP_UUID_LEN_16, .uuid.uuid16 = 0x2902};
      esp_gattc_descr_elem_t descriptor;
      uint16_t count = 1;
      uint8_t enable[2] = {1, 0};
      if (param->reg_for_notify.status != ESP_GATT_OK ||
          esp_ble_gattc_get_descr_by_char_handle(client, connection, input_handle,
                                                cccd, &descriptor, &count) != ESP_GATT_OK ||
          !count || esp_ble_gattc_write_char_descr(client, connection, descriptor.handle,
                     sizeof(enable), enable, ESP_GATT_WRITE_TYPE_RSP,
                     ESP_GATT_AUTH_REQ_NO_MITM) != ESP_OK) reject_link();
      break;
    }
    case ESP_GATTC_WRITE_DESCR_EVT: {
      // Switch the Valve service from keyboard/mouse emulation to gamepad reports.
      uint8_t valve_mode[] = {0x87, 3, 8, 7, 0};
      if (param->write.status != ESP_GATT_OK ||
          feature(valve_mode, sizeof(valve_mode)) != ESP_OK) reject_link();
      break;
    }
    case ESP_GATTC_WRITE_CHAR_EVT:
      if (state == CONFIGURING) {
        if (param->write.status == ESP_GATT_OK) state = READY;
        else reject_link();
      }
      break;
    case ESP_GATTC_NOTIFY_EVT:
      if (state == READY && param->notify.handle == input_handle) {
        notification(param->notify.value, param->notify.value_len);
      }
      break;
    case ESP_GATTC_DISCONNECT_EVT:
      reset_link(state == ERROR ? ERROR : IDLE);
      break;
    default:
      break;
  }
}

static void gap_event(esp_gap_ble_cb_event_t event, esp_ble_gap_cb_param_t *param) {
  switch (event) {
    case ESP_GAP_BLE_SCAN_PARAM_SET_COMPLETE_EVT:
      if (param->scan_param_cmpl.status != ESP_BT_STATUS_SUCCESS) state = ERROR;
      else if (state == SCANNING && esp_ble_gap_start_scanning(20) != ESP_OK) state = ERROR;
      break;
    case ESP_GAP_BLE_SCAN_START_COMPLETE_EVT:
      if (param->scan_start_cmpl.status != ESP_BT_STATUS_SUCCESS) state = ERROR;
      break;
    case ESP_GAP_BLE_SCAN_RESULT_EVT: {
      if (state != SCANNING) break;
      if (param->scan_rst.search_evt == ESP_GAP_SEARCH_INQ_CMPL_EVT) {
        state = IDLE;
        break;
      }
      if (param->scan_rst.search_evt != ESP_GAP_SEARCH_INQ_RES_EVT) break;
      uint8_t length;
      const uint8_t *name = esp_ble_resolve_adv_data(param->scan_rst.ble_adv,
                                                   ESP_BLE_AD_TYPE_NAME_CMPL, &length);
      if (!name || (length != 15 && length != 16) ||
          (length == 15 && memcmp(name, "SteamController", 15)) ||
          (length == 16 && memcmp(name, "Steam Controller", 16))) break;
      state = CONNECTING;
      memcpy(peer, param->scan_rst.bda, sizeof(peer));
      esp_ble_gap_stop_scanning();
      if (esp_ble_gattc_open(client, peer, param->scan_rst.ble_addr_type, true) != ESP_OK) state = ERROR;
      break;
    }
    case ESP_GAP_BLE_SEC_REQ_EVT:
      esp_ble_gap_security_rsp(param->ble_security.ble_req.bd_addr,
          (state == CONFIGURING || state == READY) &&
          !memcmp(peer, param->ble_security.ble_req.bd_addr, sizeof(peer)));
      break;
    default:
      break;
  }
}

void steam_init(void) {
  frames = xQueueCreate(1, sizeof(neutral));
  if (!frames || esp_ble_gap_register_callback(gap_event) != ESP_OK ||
      esp_ble_gattc_register_callback(gatt_event) != ESP_OK) {
    state = ERROR;
    return;
  }
  uint8_t auth = ESP_LE_AUTH_BOND;
  uint8_t io = ESP_IO_CAP_NONE;
  uint8_t keys = ESP_BLE_ENC_KEY_MASK | ESP_BLE_ID_KEY_MASK;
  esp_ble_gap_set_security_param(ESP_BLE_SM_AUTHEN_REQ_MODE, &auth, sizeof(auth));
  esp_ble_gap_set_security_param(ESP_BLE_SM_IOCAP_MODE, &io, sizeof(io));
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_INIT_KEY, &keys, sizeof(keys));
  esp_ble_gap_set_security_param(ESP_BLE_SM_SET_RSP_KEY, &keys, sizeof(keys));
  if (esp_ble_gattc_app_register(0) != ESP_OK) state = ERROR;
}

esp_err_t steam_pair(void) {
  if (client == ESP_GATT_IF_NONE || (state != IDLE && state != ERROR)) {
    return ESP_ERR_INVALID_STATE;
  }
  static esp_ble_scan_params_t scan = {
    .scan_type = BLE_SCAN_TYPE_ACTIVE,
    .own_addr_type = BLE_ADDR_TYPE_PUBLIC,
    .scan_filter_policy = BLE_SCAN_FILTER_ALLOW_ALL,
    .scan_interval = 0x70,
    .scan_window = 0x32,
    .scan_duplicate = BLE_SCAN_DUPLICATE_DISABLE,
  };
  state = SCANNING;
  esp_err_t result = esp_ble_gap_set_scan_params(&scan);
  if (result != ESP_OK) state = ERROR;
  return result;
}

const char *steam_status(void) {
  static const char *const names[] = {"starting","idle","scanning","connecting","configuring","ready","error"};
  return names[state];
}

bool steam_read(uint8_t input[7]) {
  if (!frames) return false;
  bool ready = state == READY;
  static bool was_ready;
  if (!ready && !was_ready) return false;
  was_ready = ready;
  memcpy(input, neutral, sizeof(neutral));
  if (ready) xQueuePeek(frames, input, 0);
  return true;
}
