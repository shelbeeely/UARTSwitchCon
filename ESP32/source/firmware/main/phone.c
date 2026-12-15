#ifdef UARTSWITCHCON_PHONE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "esp_now.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_image_format.h"
#include "esp_system.h"
#include "esp_sleep.h"
#include "esp_attr.h"
#include "esp_bt.h"
#include "esp_bt_main.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "microlink.h"

extern char pishock_microlink_task_error[96];
#include "lwip/sockets.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/timers.h"
#include "freertos/task.h"
#include "mdns.h"
#include "nvs.h"
#include "steam_ble.h"

extern const char controller_html[] asm("_binary_controller_html_start");
extern const char vice_city_txt[] asm("_binary_vice_city_txt_start");
extern const char san_andreas_txt[] asm("_binary_san_andreas_txt_start");
static QueueHandle_t input_queue;
static esp_netif_t *sta_netif;
static SemaphoreHandle_t input_lock, profile_lock, update_lock;
static TaskHandle_t profile_worker_handle;
static uint8_t enabled_profiles;
static uint32_t profile_chord;
#define CANCEL_CHORD ((1U << 12) | (1U << 13))
#define OUTPUT_HOST_CHORD ((1U << 12) | (1U << 14))
#define PHYSICAL_MASK 0xfffffU

// Packed phase: shared buttons, face buttons, D-pad, duration LE16 in ms.
enum { PHASE_SIZE = 5, MAX_SEQUENCE_BYTES = 5120, MACRO_SLOTS = 4, MACRO_BYTES = 1000 };
typedef struct {
  uint8_t *phases;
  size_t size;
  uint32_t chord;
  uint8_t pad_action;
} steam_macro_t;
static steam_macro_t macros[MACRO_SLOTS];
static unsigned latched_macros;
static bool preview_inputs;
static TickType_t preview_started;
enum { PAD_ACTION_HOLD = 0x80, PAD_HOLD_MS = 350 };
static struct {
  TickType_t pressed_at;
  bool pending;
} pad_triggers[MACRO_SLOTS];
static bool steam_sequence;
static uint8_t *sequence;
static size_t sequence_size;
static size_t next_phase;
static TickType_t phase_started;
static TickType_t phase_duration;

static void clear_sequence(void) {
  free(sequence);
  sequence = NULL;
  steam_sequence = false;
}

static unsigned phase_ms(const uint8_t *phase) {
  return phase[3] | ((unsigned)phase[4] << 8);
}

static bool valid_phases(const uint8_t *phases, size_t size) {
  if (!size || size > MAX_SEQUENCE_BYTES || size % PHASE_SIZE) return false;
  unsigned total = 0;
  for (size_t offset = 0; offset < size; offset += PHASE_SIZE) {
    const uint8_t *phase = phases + offset;
    const unsigned ms = phase_ms(phase);
    total += ms;
    if (phase[2] > 8 || ms < 35 || ms > 5000 || total > 120000) return false;
  }
  return true;
}

static void activate_sequence(uint8_t *phases, size_t size, bool from_steam) {
  clear_sequence();
  xQueueReset(input_queue);
  sequence = phases;
  sequence_size = size;
  next_phase = 0;
  phase_duration = 0;
  steam_sequence = from_steam;
}

static bool valid_pad_action(uint8_t command) {
  const unsigned action = command & ~PAD_ACTION_HOLD;
  if (command == STEAM_PAD_TRACKBALL_WHILE_HELD) return true;
  if (action == STEAM_PAD_SWAP_LEFT) return true;
  return action >= STEAM_PAD_TOGGLE_TRACKBALL && action <= STEAM_PAD_CYCLE_RIGHT;
}

static bool decode_macro(steam_macro_t *macro, const uint8_t *body, size_t size) {
  if (size <= 3 || size > 3 + MACRO_BYTES || (body[2] & 0xf0)) return false;
  const uint32_t chord = body[0] | ((uint32_t)body[1] << 8) | ((uint32_t)body[2] << 16);
  if (size == 4 && chord && valid_pad_action(body[3])) {
    *macro = (steam_macro_t){.chord = chord, .pad_action = body[3]};
    return true;
  }
  if (!valid_phases(body + 3, size - 3)) return false;
  uint8_t *phases = malloc(size - 3);
  if (!phases) return false;
  memcpy(phases, body + 3, size - 3);
  *macro = (steam_macro_t){.phases = phases, .size = size - 3, .chord = chord};
  return true;
}

static void macro_key(char key[3], unsigned profile, unsigned slot) {
  key[0] = '0' + slot;
  key[1] = profile ? '0' + profile : 0;
  key[2] = 0;
}

static void load_macros(unsigned profile, steam_macro_t target[MACRO_SLOTS]) {
  nvs_handle_t handle;
  if (nvs_open("steam_macros", NVS_READONLY, &handle) != ESP_OK) return;
  for (unsigned slot = 0; slot < MACRO_SLOTS; ++slot) {
    char key[3];
    macro_key(key, profile, slot);
    uint8_t data[3 + MACRO_BYTES];
    size_t size = sizeof(data);
    if (nvs_get_blob(handle, key, data, &size) == ESP_OK) decode_macro(&target[slot], data, size);
  }
  nvs_close(handle);
}

static esp_err_t save_macro(unsigned slot, const uint8_t *body, size_t size) {
  steam_macro_t replacement = {0};
  if (slot >= MACRO_SLOTS || (size && !decode_macro(&replacement, body, size))) return ESP_ERR_INVALID_ARG;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_macros", NVS_READWRITE, &handle);
  if (result == ESP_OK) {
    char key[3];
    macro_key(key, steam_profile(), slot);
    result = size ? nvs_set_blob(handle, key, body, size) : nvs_erase_key(handle, key);
    if (!size && result == ESP_ERR_NVS_NOT_FOUND) result = ESP_OK;
    if (result == ESP_OK) result = nvs_commit(handle);
    nvs_close(handle);
  }
  if (result != ESP_OK) {
    free(replacement.phases);
    return result;
  }
  xSemaphoreTake(input_lock, portMAX_DELAY);
  free(macros[slot].phases);
  macros[slot] = replacement;
  latched_macros |= 1U << slot;
  pad_triggers[slot].pending = false;
  xSemaphoreGive(input_lock);
  return ESP_OK;
}

static esp_err_t select_profile(unsigned profile) {
  if (profile >= STEAM_PROFILE_COUNT) return ESP_ERR_INVALID_ARG;
  if (profile == steam_profile()) return ESP_OK;
  steam_macro_t next[MACRO_SLOTS] = {0};
  load_macros(profile, next);
  xSemaphoreTake(input_lock, portMAX_DELAY);
  const esp_err_t result = steam_select_profile(profile);
  if (result == ESP_OK) {
    clear_sequence();
    const uint8_t neutral[] = {0, 0, 8, 128, 128, 128, 128};
    xQueueOverwrite(input_queue, neutral);
    latched_macros = (1U << MACRO_SLOTS) - 1;
    memset(pad_triggers, 0, sizeof(pad_triggers));
    steam_hold_trackball(false);
    for (unsigned i = 0; i < MACRO_SLOTS; ++i) {
      free(macros[i].phases);
      macros[i] = next[i];
    }
  } else {
    for (unsigned i = 0; i < MACRO_SLOTS; ++i) free(next[i].phases);
  }
  xSemaphoreGive(input_lock);
  return result;
}

static uint32_t read_chord(const uint8_t *bytes) {
  return bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16);
}

static void profile_worker(void *unused);

static bool ensure_profile_worker(void) {
  xSemaphoreTake(input_lock, portMAX_DELAY);
  const bool ready = profile_worker_handle ||
      xTaskCreate(profile_worker, "profile_cycle", 4096, NULL, 3, &profile_worker_handle) == pdPASS;
  xSemaphoreGive(input_lock);
  return ready;
}

static void load_shortcut(void) {
  nvs_handle_t handle;
  if (nvs_open("steam_chime", NVS_READONLY, &handle) != ESP_OK) return;
  uint8_t config[4];
  size_t size = sizeof(config);
  if (nvs_get_blob(handle, "profile_cycle", config, &size) == ESP_OK && size == sizeof(config)) {
    enabled_profiles = config[0] & 15;
    profile_chord = read_chord(config + 1) & PHYSICAL_MASK;
  }
  nvs_close(handle);
}

static esp_err_t save_shortcut(const uint8_t config[4]) {
  const uint32_t chord = read_chord(config + 1);
  if ((config[0] & ~15) || chord > PHYSICAL_MASK || chord == CANCEL_CHORD || chord == OUTPUT_HOST_CHORD ||
      (chord && !(chord & (chord - 1)))) return ESP_ERR_INVALID_ARG;
  if (chord && config[0] && !ensure_profile_worker()) return ESP_ERR_NO_MEM;
  nvs_handle_t handle;
  esp_err_t result = nvs_open("steam_chime", NVS_READWRITE, &handle);
  if (result != ESP_OK) return result;
  result = nvs_set_blob(handle, "profile_cycle", config, 4);
  if (result == ESP_OK) result = nvs_commit(handle);
  nvs_close(handle);
  if (result == ESP_OK) {
    xSemaphoreTake(input_lock, portMAX_DELAY);
    enabled_profiles = config[0];
    profile_chord = chord;
    xSemaphoreGive(input_lock);
  }
  return result;
}

static void profile_worker(void *unused) {
  (void)unused;
  for (;;) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    xSemaphoreTake(profile_lock, portMAX_DELAY);
    const unsigned current = steam_profile();
    for (unsigned offset = 1; offset < STEAM_PROFILE_COUNT; ++offset) {
      const unsigned candidate = (current + offset) % STEAM_PROFILE_COUNT;
      if (!(enabled_profiles & (1U << candidate))) continue;
      if (select_profile(candidate) == ESP_OK) steam_profile_cue(candidate);
      break;
    }
    xSemaphoreGive(profile_lock);
  }
}

static esp_err_t export_profile(httpd_req_t *req) {
  const size_t capacity = 1 + STEAM_MAP_SIZE + 6 + MACRO_SLOTS * (5 + MACRO_BYTES);
  uint8_t *data = malloc(capacity);
  if (!data) return ESP_ERR_NO_MEM;
  data[0] = 3;
  steam_map_status(data + 1);
  unsigned ignored;
  steam_trackpad_status(data + 1 + STEAM_MAP_SIZE, &ignored);
  steam_pad_modes(data + 1 + STEAM_MAP_SIZE + 3);
  size_t end = 1 + STEAM_MAP_SIZE + 6;
  xSemaphoreTake(input_lock, portMAX_DELAY);
  for (unsigned i = 0; i < MACRO_SLOTS; ++i) {
    const steam_macro_t *macro = &macros[i];
    const size_t payload = macro->pad_action ? 1 : macro->size;
    data[end++] = payload & 255;
    data[end++] = payload >> 8;
    data[end++] = macro->chord & 255;
    data[end++] = (macro->chord >> 8) & 255;
    data[end++] = macro->chord >> 16;
    if (macro->pad_action) data[end] = macro->pad_action;
    else if (payload) memcpy(data + end, macro->phases, payload);
    end += payload;
  }
  xSemaphoreGive(input_lock);
  httpd_resp_set_type(req, "application/octet-stream");
  const esp_err_t result = httpd_resp_send(req, (const char *)data, end);
  free(data);
  return result;
}

static esp_err_t restore_profile(const uint8_t *data, size_t size) {
  if (size < 25 + 5 * MACRO_SLOTS || data[0] >= STEAM_PROFILE_COUNT || (data[1] < 1 || data[1] > 3)) {
    return ESP_ERR_INVALID_ARG;
  }
  const uint8_t *map = data + 2;
  const uint8_t *tune = map + STEAM_MAP_SIZE;
  for (unsigned i = 0; i < STEAM_MAP_SIZE; ++i) {
    if (map[i] > 19 || (map[i] == 19 && i != 17)) return ESP_ERR_INVALID_ARG;
  }
  if (tune[0] < 25 || tune[0] > 200 || tune[1] > 35 || tune[2] > 1) return ESP_ERR_INVALID_ARG;
  size_t offsets[MACRO_SLOTS], lengths[MACRO_SLOTS];
  const uint8_t default_modes[3] = {0};
  const uint8_t *modes = default_modes;
  size_t offset = 25;
  if (data[1] >= 2) {
    if (size < offset + 3 + 5 * MACRO_SLOTS ||
        tune[3] > STEAM_LEFT_PAD_MODE_MAX || tune[4] > STEAM_RIGHT_PAD_MODE_MAX || tune[5] > 100) return ESP_ERR_INVALID_ARG;
    modes = tune + 3;
    offset += 3;
  }
  for (unsigned slot = 0; slot < MACRO_SLOTS; ++slot) {
    if (size - offset < 5) return ESP_ERR_INVALID_ARG;
    const size_t phases = data[offset] | ((size_t)data[offset + 1] << 8);
    const uint8_t *entry = data + offset + 2;
    const uint32_t chord = read_chord(entry);
    if (phases > MACRO_BYTES || phases > size - offset - 5 ||
        chord > PHYSICAL_MASK || (!phases && chord) ||
        (!chord && phases && (data[1] < 3 || phases == 1)) ||
        (phases && !(data[1] == 3 && phases == 1 &&
          valid_pad_action(entry[3])) &&
         !valid_phases(entry + 3, phases))) return ESP_ERR_INVALID_ARG;
    offsets[slot] = offset + 2;
    lengths[slot] = phases ? 3 + phases : 0;
    offset += 5 + phases;
  }
  if (offset != size) return ESP_ERR_INVALID_ARG;
  esp_err_t result = select_profile(data[0]);
  if (result == ESP_OK) result = steam_set_map(map);
  if (result == ESP_OK) result = steam_set_trackpad(tune);
  if (result == ESP_OK) result = steam_set_pad_modes(modes);
  for (unsigned slot = 0; slot < MACRO_SLOTS && result == ESP_OK; ++slot) {
    result = save_macro(slot, data + offsets[slot], lengths[slot]);
  }
  return result;
}

static TimerHandle_t reconnect_timer;
static httpd_handle_t controller_server;
static char hostname[24] = "uartswitchcon";

bool phone_switch_connected(void);
bool phone_switch_link_busy(void);
void phone_load_hosts(void);
void phone_output_status(uint8_t slots[2][6], uint8_t active[6], unsigned *selected,
                         int *auth_error, bool *rejected);
esp_err_t phone_save_host(unsigned command);
esp_err_t phone_select_host(unsigned selected);
bool phone_cycle_host(void);
int phone_switch_report(unsigned *buttons);
esp_err_t phone_pair_switch(void);

static bool read_body(httpd_req_t *req, void *body, size_t size) {
  size_t received = 0;
  while (received < size) {
    int count = httpd_req_recv(req, (char *)body + received, size - received);
    if (count <= 0) return false;
    received += count;
  }
  return true;
}

static SemaphoreHandle_t tunnel_lock;
static bool tunnel_enabled;
static bool phoneless_requested, standby_requested;
static RTC_DATA_ATTR bool standby_session;

static void timed_standby(void) {
  const bool timer_wake = esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER;
  const TickType_t idle_window = pdMS_TO_TICKS(timer_wake ? 20000 : 75000);
  TickType_t last_active = xTaskGetTickCount();
  for (;;) {
    const TickType_t now = xTaskGetTickCount();
    const char *steam = steam_status();
    if (phone_switch_link_busy() || !steam_has_peer() || steam_reconnect_paused() ||
        !strcmp(steam, "starting") || !strcmp(steam, "connecting") ||
        !strcmp(steam, "configuring") || !strcmp(steam, "ready")) {
      last_active = now;
    } else if (now - last_active >= idle_window && strcmp(steam, "reconnecting")) {
      if (esp_sleep_enable_timer_wakeup(10000000ULL) != ESP_OK) return;
      if (esp_bluedroid_disable() != ESP_OK) return;
      if (esp_bt_controller_disable() != ESP_OK) esp_restart();
      standby_session = true;
      esp_deep_sleep_start();
    }
    vTaskDelay(pdMS_TO_TICKS(250));
  }
}

static void standby_worker(void *unused) {
  (void)unused;
  timed_standby();
  vTaskDelete(NULL);
}
static bool espnow_requested;
static esp_err_t espnow_status;
static uint32_t tunnel_ip;
static char tunnel_url[MICROLINK_AUTH_URL_MAX];
static char tunnel_state[320] = "off";

static uint32_t request_destination(httpd_req_t *req) {
  struct sockaddr_storage address;
  socklen_t size = sizeof(address);
  if (getsockname(httpd_req_to_sockfd(req), (struct sockaddr *)&address, &size) != 0) return 0;
  if (address.ss_family == AF_INET)
    return ntohl(((struct sockaddr_in *)&address)->sin_addr.s_addr);
#if CONFIG_LWIP_IPV6
  if (address.ss_family == AF_INET6) {
    const struct in6_addr *ip = &((struct sockaddr_in6 *)&address)->sin6_addr;
    if (IN6_IS_ADDR_V4MAPPED(ip)) {
      uint32_t ipv4;
      memcpy(&ipv4, &ip->s6_addr[12], sizeof(ipv4));
      return ntohl(ipv4);
    }
  }
#endif
  return 0;
}

static bool tailnet_destination(uint32_t ip) {
  return (ip & UINT32_C(0xffc00000)) == UINT32_C(0x64400000);
}

static bool tunnel_request(uint32_t destination, const char *host) {
  if (!tunnel_lock || !destination) return false;
  xSemaphoreTake(tunnel_lock, portMAX_DELAY);
  const uint32_t ip = tunnel_enabled ? tunnel_ip : 0;
  xSemaphoreGive(tunnel_lock);
  if (destination != ip) return false;
  char address[16];
  microlink_ip_to_str(ip, address);
  return !strcmp(address, host);
}

static bool discovery_running;

static void start_discovery(void) {
  if (discovery_running || mdns_init() != ESP_OK) return;
  discovery_running = true;
  mdns_hostname_set(hostname);
  mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
  mdns_service_add(NULL, "_uartswitchcon", "_tcp", 80, NULL, 0);
}

static esp_err_t reduce_local_services(void) {
  const esp_err_t result = esp_wifi_set_mode(WIFI_MODE_STA);
  if (result != ESP_OK) return result;
  if (discovery_running) {
    mdns_free();
    discovery_running = false;
  }
  return ESP_OK;
}

static bool restore_local_services(void) {
  if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) return false;
  start_discovery();
  return true;
}

static bool home_wifi_ready(void) {
  esp_netif_ip_info_t address;
  wifi_ap_record_t ap;
  return esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
      esp_netif_get_ip_info(sta_netif, &address) == ESP_OK && address.ip.addr;
}

static void log_tailnet_heap(const char *stage) {
  const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  ESP_LOGI("tailnet", "%s: %u B free, %u B largest block", stage,
      (unsigned)heap_caps_get_free_size(caps),
      (unsigned)heap_caps_get_largest_free_block(caps));
}

static const uint8_t broadcast_address[6] = {255, 255, 255, 255, 255, 255};

static esp_err_t send_discovery_beacon(bool *initialized) {
  if (!*initialized) {
    esp_err_t result = esp_now_init();
    if (result != ESP_OK) return result;
    esp_now_peer_info_t peer = {.ifidx = WIFI_IF_STA};
    memcpy(peer.peer_addr, broadcast_address, sizeof(peer.peer_addr));
    result = esp_now_add_peer(&peer);
    if (result != ESP_OK) {
      esp_now_deinit();
      return result;
    }
    *initialized = true;
  }

  uint8_t packet[10] = {'U', 'S', 'C', 'N', 1};
  wifi_second_chan_t secondary;
  const esp_err_t channel = esp_wifi_get_channel(&packet[5], &secondary);
  if (channel != ESP_OK) return channel;
  esp_netif_ip_info_t address;
  if (home_wifi_ready() && esp_netif_get_ip_info(sta_netif, &address) == ESP_OK)
    memcpy(&packet[6], &address.ip.addr, 4);
  return esp_now_send(broadcast_address, packet, sizeof(packet));
}

static void tunnel_worker(void *arg) {
  (void)arg;
  microlink_t *node = NULL;
  bool espnow_initialized = false;
  TickType_t last_beacon = 0;
  char startup_error[320] = "";
  unsigned heap_with_local_services = 0;
  unsigned heap_after_init = 0;
  const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  bool local_services_reduced = false;
  for (;;) {
    xSemaphoreTake(tunnel_lock, portMAX_DELAY);
    const bool phoneless = phoneless_requested;
    const bool standby = standby_requested;
    const bool beacon = espnow_requested && !phoneless;
    const bool enabled = tunnel_enabled && !phoneless;
    xSemaphoreGive(tunnel_lock);
    const char *state = enabled ? "waiting for Wi-Fi" : "off";
    uint32_t ip = 0;
    char url[MICROLINK_AUTH_URL_MAX] = "";
    const bool online = enabled && home_wifi_ready();
    bool restore_services = !online;
    if (!enabled) startup_error[0] = 0;
    if (!online && node) {
      if (microlink_stop(node) == ESP_OK) {
        microlink_destroy(node);
        node = NULL;
      } else {
        state = "stopping";
      }
    } else if (online) {
      if (!node && !startup_error[0]) {
        heap_with_local_services = heap_caps_get_free_size(caps);
        log_tailnet_heap("before stopping local services");
        const esp_err_t reduced = reduce_local_services();
        if (reduced != ESP_OK) {
          snprintf(startup_error, sizeof(startup_error),
              "Could not pause setup hotspot (%s). Disable and re-enable to retry.",
              esp_err_to_name(reduced));
        } else {
          local_services_reduced = true;
        }
      }
      if (!node && !startup_error[0] && home_wifi_ready()) {
        microlink_config_t config = {.device_name = hostname};
        const unsigned free_before = heap_caps_get_free_size(caps);
        log_tailnet_heap("before MicroLink init");
        // Keep one contiguous region clear while MicroLink allocates its
        // context and queues. Release it before FreeRTOS creates the tasks.
        const size_t task_reserve_bytes = 34 * 1024;
        void *task_reserve = heap_caps_malloc(task_reserve_bytes, caps);
        const bool reserved = task_reserve != NULL;
        node = microlink_init(&config);
        heap_caps_free(task_reserve);
        if (!node && reserved) {
          // Some layouts need the region for the context itself.
          node = microlink_init(&config);
        }
        ESP_LOGI("tailnet", "Contiguous task reserve: %s",
                 reserved ? "available before init" : "unavailable before init");
        heap_after_init = heap_caps_get_free_size(caps);
        log_tailnet_heap("after MicroLink init");
        const unsigned largest_after_init = heap_caps_get_largest_free_block(caps);
        const esp_err_t result = node ? microlink_start(node) : ESP_OK;
        if (node) log_tailnet_heap("after MicroLink task startup");
        if (!node || result != ESP_OK) {
          snprintf(startup_error, sizeof(startup_error),
              "Tailscale %s failed (%s). Free RAM: local services %u B, paused %u B, after init %u B. Largest after init %u B. %s%sDisable and re-enable to retry.",
              node ? "task startup" : "initialization",
              node ? esp_err_to_name(result) : "no context",
              heap_with_local_services, free_before, heap_after_init, largest_after_init,
              node ? pishock_microlink_task_error : "",
              node && pishock_microlink_task_error[0] ? ". " : "");
          if (node) microlink_destroy(node);
          node = NULL;
        }
      }
      if (startup_error[0]) {
        state = startup_error;
        restore_services = true;
      }
      if (!node && !home_wifi_ready()) restore_services = true;
      if (node) {
        switch (microlink_get_state(node)) {
          case ML_STATE_CONNECTED:
            ip = microlink_get_vpn_ip(node);
            state = "connected";
            break;
          case ML_STATE_NEEDS_LOGIN:
            microlink_get_auth_url(node, url, sizeof(url));
            state = "sign-in required";
            break;
          case ML_STATE_AUTH_FAILED: state = "sign-in failed"; restore_services = true; break;
          case ML_STATE_ERROR: state = "connection failed"; restore_services = true; break;
          default: state = "connecting"; break;
        }
      }
    }
    if (!beacon && espnow_initialized) {
      esp_now_deinit();
      espnow_initialized = false;
    } else if (beacon && (!last_beacon ||
               xTaskGetTickCount() - last_beacon >= pdMS_TO_TICKS(3000))) {
      last_beacon = xTaskGetTickCount();
      const esp_err_t result = send_discovery_beacon(&espnow_initialized);
      xSemaphoreTake(tunnel_lock, portMAX_DELAY);
      espnow_status = result;
      xSemaphoreGive(tunnel_lock);
    }
    if (!beacon) last_beacon = 0;
    if (phoneless && !node) {
      const esp_err_t stopped = esp_wifi_stop();
      if (stopped == ESP_OK) {
        if (discovery_running) {
          mdns_free();
          discovery_running = false;
        }
        xTimerStop(reconnect_timer, portMAX_DELAY);
        esp_wifi_deinit();
        if (httpd_stop(controller_server) == ESP_OK) {
          if (standby) timed_standby();
          vTaskDelete(NULL);
          return;
        }
        ESP_LOGW("phoneless", "Could not release the HTTP server");
        if (standby) timed_standby();
        vTaskSuspend(NULL);
      }
      state = "Could not stop Wi-Fi for phoneless play";
    }
    if (!phoneless && restore_services && local_services_reduced && restore_local_services())
      local_services_reduced = false;
    xSemaphoreTake(tunnel_lock, portMAX_DELAY);
    if (strcmp(tunnel_state, state) && (ip || url[0])) log_tailnet_heap(state);
    tunnel_ip = ip;
    snprintf(tunnel_state, sizeof(tunnel_state), "%s", state);
    memcpy(tunnel_url, url, sizeof(url));
    xSemaphoreGive(tunnel_lock);
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(beacon ? 3000 : (!phoneless && !node && !local_services_reduced && (!enabled || startup_error[0]) ? 60000 : 2000)));
  }
}

static TaskHandle_t tunnel_task;

static bool local_request(httpd_req_t *req) {
  char host[48];
  if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
    return false;
  }
  const uint32_t destination = request_destination(req);
  if (tailnet_destination(destination)) return tunnel_request(destination, host);
  char name[32];
  snprintf(name, sizeof(name), "%s.local", hostname);
  if (!strcmp(host, name) || !strcmp(host, "192.168.4.1")) return true;
  esp_netif_ip_info_t address;
  if (esp_netif_get_ip_info(sta_netif, &address) != ESP_OK ||
      !address.ip.addr) return false;
  char ip[16];
  snprintf(ip, sizeof(ip), IPSTR, IP2STR(&address.ip));
  return !strcmp(host, ip);
}

static bool management_request(httpd_req_t *req) {
  char marker[2];
  return local_request(req) &&
      httpd_req_get_hdr_value_str(req, "X-UARTSwitchCon", marker, sizeof(marker)) == ESP_OK &&
      !strcmp(marker, "1");
}


static esp_err_t tunnel_control(httpd_req_t *req) {
  if (!tunnel_task || !local_request(req))
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Tunnel unavailable");
  if (req->method == HTTP_POST) {
    char value;
    if (!management_request(req) || req->content_len != 1 ||
        !read_body(req, &value, 1) || (value != '0' && value != '1'))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Send 0 or 1");
    nvs_handle_t storage;
    esp_err_t result = nvs_open("tailnet", NVS_READWRITE, &storage);
    if (result == ESP_OK) {
      result = nvs_set_u8(storage, "enabled", value == '1');
      if (result == ESP_OK) result = nvs_commit(storage);
      nvs_close(storage);
    }
    if (result != ESP_OK)
      return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Settings could not be saved");
    xSemaphoreTake(tunnel_lock, portMAX_DELAY);
    tunnel_enabled = value == '1';
    if (!tunnel_enabled) tunnel_ip = 0;
    xSemaphoreGive(tunnel_lock);
    xTaskNotifyGive(tunnel_task);
    return httpd_resp_send(req, "", 0);
  }
  const bool remote = tailnet_destination(request_destination(req));
  char response[MICROLINK_AUTH_URL_MAX + sizeof(tunnel_state) + 24], ip[16] = "";
  xSemaphoreTake(tunnel_lock, portMAX_DELAY);
  if (tunnel_ip) microlink_ip_to_str(tunnel_ip, ip);
  snprintf(response, sizeof(response), "%u\n%s\n%s\n%s",
      (unsigned)tunnel_enabled, tunnel_state, ip, remote ? "" : tunnel_url);
  xSemaphoreGive(tunnel_lock);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t show_cheats(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  return httpd_resp_send(req, req->user_ctx, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t show_controller(httpd_req_t *req) {
  if (!local_request(req)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid host");
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_send(req, controller_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t receive_input(httpd_req_t *req) {
  char type[32];
  uint8_t input[7] = {0, 0, 8, 128, 128, 128, 128};
  if (!local_request(req) || (req->content_len != 3 && req->content_len != sizeof(input)) ||
      httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
      strcmp(type, "application/octet-stream") != 0) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid input");
  }
  if (!read_body(req, input, req->content_len)) return ESP_FAIL;
  if (input[2] > 8) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid direction");
  }
  xSemaphoreTake(input_lock, portMAX_DELAY);
  clear_sequence();
  xQueueOverwrite(input_queue, input);
  xSemaphoreGive(input_lock);
  return httpd_resp_send(req, "", 0);
}

static esp_err_t start_sequence(httpd_req_t *req) {
  const size_t size = req->content_len;
  if (!management_request(req) || !size || size > MAX_SEQUENCE_BYTES ||
      size % PHASE_SIZE != 0) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid sequence length");
  }
  uint8_t *phases = malloc(size);
  if (!phases) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Sequence memory unavailable");
  if (!read_body(req, phases, size)) {
    free(phases);
    return ESP_FAIL;
  }
  if (!valid_phases(phases, size)) {
    free(phases);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid or too long sequence");
  }
  if (!phone_switch_connected()) {
    free(phases);
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Pair the Switch before playing a sequence");
  }
  xSemaphoreTake(input_lock, portMAX_DELAY);
  activate_sequence(phases, size, false);
  xSemaphoreGive(input_lock);
  return httpd_resp_send(req, "", 0);
}

static void play_steam_macro(const steam_macro_t *macro) {
  if (!macro->size) return;
  uint8_t *phases = malloc(macro->size);
  if (!phases) return;
  memcpy(phases, macro->phases, macro->size);
  activate_sequence(phases, macro->size, true);
  steam_event_cue(STEAM_CUE_MACRO);
}

// A tap fires on release. A hold fires once at the threshold.
static void update_pad_trigger(unsigned slot, unsigned command, bool held,
                               bool was_held, bool blocked, TickType_t now) {
  if (blocked) {
    pad_triggers[slot].pending = false;
    return;
  }
  if (held && !was_held) {
    pad_triggers[slot].pressed_at = now;
    pad_triggers[slot].pending = true;
  }
  if (!pad_triggers[slot].pending) return;
  const bool hold_action = command & PAD_ACTION_HOLD;
  const bool long_press = now - pad_triggers[slot].pressed_at >= pdMS_TO_TICKS(PAD_HOLD_MS);
  if ((hold_action && held && long_press) || (!hold_action && !held && !long_press)) {
    steam_apply_pad_action(command & ~PAD_ACTION_HOLD);
    steam_event_cue(STEAM_CUE_MODE);
    pad_triggers[slot].pending = false;
  } else if (!held) {
    pad_triggers[slot].pending = false;
  }
}

bool phone_read(uint8_t input[7]) {
  static const uint8_t neutral[7] = {0, 0, 8, 128, 128, 128, 128};
  if (!input_queue || !input_lock) return false;
  xSemaphoreTake(input_lock, portMAX_DELAY);
  bool received = false;
  static TickType_t last_manual;
  static bool manual_seen;
  const TickType_t now = xTaskGetTickCount();
  const bool manual = uxQueueMessagesWaiting(input_queue) ||
      (manual_seen && now - last_manual < pdMS_TO_TICKS(350));
  uint8_t pad_modes[3];
  steam_active_pad_modes(pad_modes);
  uint32_t pressed = steam_map_status(NULL);
  if (pad_modes[0] == STEAM_LEFT_PAD_RADIAL) pressed &= ~(1U << (steam_left_swapped() ? 19 : 17));
  static uint32_t previous_buttons;
  static bool links_ready, ready_cued;
  const bool both_ready = !strcmp(steam_status(), "ready") && phone_switch_connected();
  if (both_ready && !links_ready) ready_cued = false;
  links_ready = both_ready;
  if (both_ready && !ready_cued) ready_cued = steam_event_cue(STEAM_CUE_READY);
  if ((pressed & ~previous_buttons) && both_ready) steam_event_cue(STEAM_CUE_BUTTON);
  previous_buttons = pressed;
  if (preview_inputs && now - preview_started >= pdMS_TO_TICKS(60000)) preview_inputs = false;
  if (preview_inputs) {
    clear_sequence();
    xQueueReset(input_queue);
    uint8_t ignored;
    steam_read_radial_slot(&ignored);
    steam_hold_trackball(false);
    latched_macros = (1U << MACRO_SLOTS) - 1;
    memset(pad_triggers, 0, sizeof(pad_triggers));
    memcpy(input, neutral, sizeof(neutral));
    xSemaphoreGive(input_lock);
    return true;
  }
  const bool host_chord = pressed == OUTPUT_HOST_CHORD;
  static bool host_switch_held, host_switched;
  if (host_chord && !host_switch_held) host_switched = phone_cycle_host();
  host_switch_held = host_chord;
  const bool host_switch = host_chord && host_switched;
  const bool cancel = (pressed & CANCEL_CHORD) == CANCEL_CHORD;
  const bool cycle = profile_worker_handle && profile_chord && pressed == profile_chord && enabled_profiles;
  static bool cycle_held;
  if (cancel) {
    clear_sequence();
    xQueueReset(input_queue);
  } else if (cycle && !cycle_held && profile_worker_handle) {
    xTaskNotifyGive(profile_worker_handle);
  }
  cycle_held = cycle;
  if (host_switch) {
    clear_sequence();
    memcpy(input, neutral, sizeof(neutral));
    xSemaphoreGive(input_lock);
    return true;
  }
  unsigned held_macros = 0;
  bool held_sequence_trigger = false;
  bool hold_trackball = false;
  for (unsigned slot = 0; slot < MACRO_SLOTS; ++slot) {
    const steam_macro_t *macro = &macros[slot];
    const unsigned bit = 1U << slot;
    const bool held = macro->chord && (pressed & macro->chord) == macro->chord;
    if (held) held_macros |= bit;
    if (macro->pad_action == STEAM_PAD_TRACKBALL_WHILE_HELD) {
      // Use the same re-arm rules as the other saved bindings.
      if (!held || cancel || cycle) pad_triggers[slot].pending = false;
      else if (!(latched_macros & bit)) pad_triggers[slot].pending = true;
      hold_trackball |= pad_triggers[slot].pending;
      continue;
    }
    if (macro->pad_action) {
      update_pad_trigger(slot, macro->pad_action, held, latched_macros & bit,
                         cancel || cycle || strcmp(steam_status(), "ready"), now);
      continue;
    }
    if (!held) continue;
    held_sequence_trigger = true;
    if (cancel || cycle || sequence || manual || (latched_macros & bit) || !phone_switch_connected()) continue;
    play_steam_macro(macro);
  }
  latched_macros = held_macros;
  steam_hold_trackball(hold_trackball);
  uint8_t radial_slot;
  if (steam_read_radial_slot(&radial_slot) && radial_slot < MACRO_SLOTS &&
      !cancel && !cycle && !sequence && !manual && phone_switch_connected()) {
    play_steam_macro(&macros[radial_slot]);
  }
  if (cancel || cycle) {
    memcpy(input, neutral, sizeof(neutral));
    received = true;
  } else if (!sequence) {
    received = xQueueReceive(input_queue, input, 0) == pdTRUE;
    const TickType_t now = xTaskGetTickCount();
    if (received) {
      last_manual = now;
      // A browser release is a neutral frame. Deliver it once, then let
      // the physical controller resume on the next input tick.
      manual_seen = memcmp(input, neutral, sizeof(neutral)) != 0;
    } else if (!manual_seen || now - last_manual >= pdMS_TO_TICKS(350)) {
      if (held_sequence_trigger) {
        memcpy(input, neutral, sizeof(neutral));
        received = true;
      } else {
        received = steam_read(input);
      }
    }
  } else {
    const TickType_t now = xTaskGetTickCount();
    const bool switch_connected = phone_switch_connected() &&
        (!steam_sequence || !strcmp(steam_status(), "ready"));
    if (!switch_connected || now - phase_started >= phase_duration) {
      memcpy(input, neutral, sizeof(neutral));
      if (!switch_connected || next_phase == sequence_size) {
        clear_sequence();
      } else {
        const uint8_t *phase = sequence + next_phase;
        memcpy(input, phase, 3);
        phase_started = now;
        phase_duration = pdMS_TO_TICKS(phase_ms(phase));
        next_phase += PHASE_SIZE;
      }
      received = true;
    } else {
      // Refresh a held phase so the normal input watchdog remains active.
      memcpy(input, neutral, sizeof(neutral));
      memcpy(input, sequence + next_phase - PHASE_SIZE, 3);
      received = true;
    }
  }
  xSemaphoreGive(input_lock);
  return received;
}

static void reconnect(TimerHandle_t timer) {
  wifi_config_t config;
  if (esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK &&
      config.sta.ssid[0]) {
    esp_wifi_connect();
  }
}

static void wifi_event(void *context, esp_event_base_t base, int32_t id, void *data) {
  (void)context;
  (void)base;
  (void)data;
  if (id == WIFI_EVENT_STA_START || id == WIFI_EVENT_STA_DISCONNECTED)
    xTimerReset(reconnect_timer, 0);
}

static esp_err_t api_info(httpd_req_t *req) {
  if (!local_request(req)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid host");
  static const char response[] =
      "{"
      "\"api_version\":1,"
      "\"device\":\"pishock-2023\","
      "\"controller\":\"switch-pro\","
      "\"endpoints\":{"
      "\"status\":\"/status\","
      "\"input\":\"/input\","
      "\"sequence\":\"/sequence\","
      "\"pair\":\"/pair\","
      "\"wifi\":\"/wifi\","
      "\"tailnet\":\"/tailnet\","
      "\"espnow\":\"/espnow\","
      "\"firmware\":\"/update\","
      "\"firmware_keep\":\"/keep-firmware\","
      "\"firmware_rollback\":\"/rollback\","
      "\"steam\":\"/steam\""
      "}"
      "}";
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t steam_control(httpd_req_t *req) {
  const size_t size = req->content_len;
  if (!management_request(req) || !size || size > 29 + MACRO_SLOTS * (5 + MACRO_BYTES)) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Steam Controller request");
  }
  uint8_t command;
  if (!read_body(req, &command, 1)) return ESP_FAIL;
  if (command == 18 && size > 1) {
    uint8_t *backup = malloc(size - 1);
    if (!backup) return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Profile memory unavailable");
    const bool received = read_body(req, backup, size - 1);
    if (!received) {
      free(backup);
      return ESP_FAIL;
    }
    xSemaphoreTake(profile_lock, portMAX_DELAY);
    const esp_err_t result = restore_profile(backup, size - 1);
    xSemaphoreGive(profile_lock);
    free(backup);
    if (result != ESP_OK) {
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(result));
    }
    return httpd_resp_send(req, "", 0);
  }
  uint8_t body[5 + MACRO_BYTES];
  if (size > sizeof(body)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid payload size");
  if (!read_body(req, body + 1, size - 1)) return ESP_FAIL;
  if ((command == 0 && size != 1 && size != 7) ||
      (command == 9 && (size <= 1 || size > 1 + STEAM_JINGLE_MAX_BYTES)) ||
      (command == 10 && size != 1 + STEAM_MAP_SIZE) ||
      (command == 12 && size <= 5) ||
      ((command == 13 || command == 14) && size != 2) ||
      (command == 15 && size != 4) ||
      (command == 16 && size != 5) ||
      (command == 21 && size != 2) ||
      (command == 22 && size != 4) ||
      ((command == 23 || command == 28 || command == 29 || command == 30) && size != 2) ||
      ((command == 26 || command == 27 || command == 38) && size != 1 + STEAM_CHIME_TUNING_SIZE) ||
      (command == 31 && size != 3) ||
      (command == 32 && size != 3) ||
      ((command == 34 || command == 36 || command == 37) && size != 2) ||
      (command != 38 && command != 36 && command != 37 && command != 32 && command != 34 && command != 31 && command != 26 && command != 27 && command != 0 && command != 9 && command != 10 && command != 12 && command != 13 && command != 14 && command != 15 && command != 16 && command != 21 && command != 22 && command != 23 && command != 28 && command != 29 && command != 30 && size != 1)) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Steam Controller payload");
  }
  xSemaphoreTake(profile_lock, portMAX_DELAY);
  if (command == 25) {
    xSemaphoreGive(profile_lock);
    steam_scan_device_t devices[STEAM_SCAN_LIMIT];
    const size_t count = steam_scan_results(devices);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_type(req, "application/octet-stream");
    return httpd_resp_send(req, (const char *)devices, count * sizeof(*devices));
  }
  if (command == 17) {
    const esp_err_t exported = export_profile(req);
    xSemaphoreGive(profile_lock);
    return exported == ESP_ERR_NO_MEM ?
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Profile memory unavailable") : exported;
  }
  esp_err_t result = ESP_OK;
  switch (command) {
    case 0: result = steam_pair(size == 7 ? body + 1 : NULL); break;
    case 1: result = steam_pulse(0); break;
    case 2: result = steam_pulse(1); break;
    case 3: steam_enable_rumble(true); break;
    case 4: steam_enable_rumble(false); break;
    case 5: result = steam_jingle_play(); break;
    case 6: result = steam_jingle_save(NULL, 0); break;
    case 7: result = steam_jingle_set_autoplay(true); break;
    case 8: result = steam_jingle_set_autoplay(false); break;
    case 9: result = steam_jingle_save(body + 1, req->content_len - 1); break;
    case 10: result = steam_set_map(body + 1); break;
    case 11: result = steam_set_map(NULL); break;
    case 12: result = save_macro(body[1], body + 2, size - 2); break;
    case 13: result = save_macro(body[1], NULL, 0); break;
    case 14: result = select_profile(body[1]); break;
    case 15: result = steam_set_trackpad(body + 1); break;
    case 16: result = save_shortcut(body + 1); break;
    case 19: result = steam_forget_peer(); break;
    case 20: result = steam_reconnect_now(); break;
    case 21:
      if (body[1] > 1) result = ESP_ERR_INVALID_ARG;
      else steam_pause_reconnect(body[1] != 0);
      break;
    case 22: result = steam_set_pad_modes(body + 1); break;
    case 23: result = steam_set_rumble_gain(body[1]); break;
    case 24: result = steam_scan_nearby(); break;
    case 26: result = steam_jingle_preview(body + 1); break;
    case 27: result = steam_jingle_set_tuning(body + 1); break;
    case 29: result = steam_set_motion_mode(body[1]); break;
    case 30: result = steam_set_logo_brightness(body[1]); break;
    case 31: result = steam_set_gyro_aim(body[1], body[2]); break;
    case 32: result = steam_set_qol(body + 1); break;
    case 33: result = steam_zero_gyro(); break;
    case 34:
      if (body[1] > 1) result = ESP_ERR_INVALID_ARG;
      else {
        xSemaphoreTake(input_lock, portMAX_DELAY);
        preview_inputs = body[1];
        preview_started = xTaskGetTickCount();
        xSemaphoreGive(input_lock);
      }
      break;
    case 28:
      if (body[1] > 1) result = ESP_ERR_INVALID_ARG;
      else steam_set_left_swap(body[1] != 0);
      break;
    case 36: result = phone_save_host(body[1]); break;
    case 37: result = phone_select_host(body[1]); break;
    case 38: result = steam_jingle_sweep(body + 1); break;
    default: result = ESP_ERR_INVALID_ARG; break;
  }
  xSemaphoreGive(profile_lock);
  if (result != ESP_OK) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, esp_err_to_name(result));
  }
  return httpd_resp_send(req, "", 0);
}

static bool firmware_trial(void) {
  esp_ota_img_states_t state;
  return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
      state == ESP_OTA_IMG_PENDING_VERIFY;
}

static const esp_partition_t *previous_firmware(void) {
  const esp_partition_t *slot = esp_ota_get_next_update_partition(NULL);
  esp_app_desc_t info;
  if (!slot || esp_ota_get_partition_description(slot, &info) != ESP_OK ||
      strcmp(info.project_name, "OpenSwitchPad") ||
      strncmp(info.version, "pishock-ota-", sizeof("pishock-ota-") - 1)) return NULL;
  esp_ota_img_states_t state;
  if (esp_ota_get_state_partition(slot, &state) == ESP_OK &&
      (state == ESP_OTA_IMG_INVALID || state == ESP_OTA_IMG_ABORTED)) return NULL;
  return slot;
}

static esp_err_t network_status(httpd_req_t *req) {
  if (!local_request(req)) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid host");
  esp_netif_ip_info_t address;
  wifi_ap_record_t ap;
  bool online = esp_wifi_sta_get_ap_info(&ap) == ESP_OK &&
      esp_netif_get_ip_info(sta_netif, &address) == ESP_OK &&
      address.ip.addr;
  char ip[16] = "";
  if (online) snprintf(ip, sizeof(ip), IPSTR, IP2STR(&address.ip));
  wifi_config_t config;
  bool saved = esp_wifi_get_config(WIFI_IF_STA, &config) == ESP_OK &&
      config.sta.ssid[0];
  xSemaphoreTake(input_lock, portMAX_DELAY);
  bool sequence_active = sequence != NULL;
  const bool testing = preview_inputs;
  const unsigned cycle_profiles = enabled_profiles;
  const unsigned cycle_chord = profile_chord;
  unsigned chords[MACRO_SLOTS], actions[MACRO_SLOTS];
  unsigned macro_slots = 0;
  for (unsigned i = 0; i < MACRO_SLOTS; ++i) {
    chords[i] = macros[i].chord;
    actions[i] = macros[i].pad_action;
    if (macros[i].size || actions[i]) macro_slots |= 1U << i;
  }
  xSemaphoreGive(input_lock);
  const steam_diagnostics_t steam = steam_diagnostics();
  uint8_t map[STEAM_MAP_SIZE];
  const unsigned pressed = steam_map_status(map);
  char mapping[2 * STEAM_MAP_SIZE + 1];
  static const char hex[] = "0123456789abcdef";
  for (unsigned i = 0; i < STEAM_MAP_SIZE; ++i) {
    mapping[2 * i] = hex[map[i] >> 4];
    mapping[2 * i + 1] = hex[map[i] & 15];
  }
  mapping[2 * STEAM_MAP_SIZE] = 0;
  uint8_t trackpad[3];
  unsigned position;
  steam_trackpad_status(trackpad, &position);
  uint8_t modes[3];
  steam_pad_modes(modes);
  unsigned switch_buttons;
  const int switch_age = phone_switch_report(&switch_buttons);
  uint8_t peer[6];
  char peer_text[18] = "";
  if (steam_saved_address(peer)) {
    snprintf(peer_text, sizeof(peer_text), "%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)peer[0], (unsigned)peer[1], (unsigned)peer[2],
             (unsigned)peer[3], (unsigned)peer[4], (unsigned)peer[5]);
  }
  uint8_t active_modes[3];
  steam_active_pad_modes(active_modes);
  const steam_telemetry_t telemetry = steam_telemetry();
  uint8_t tuning[STEAM_CHIME_TUNING_SIZE];
  steam_jingle_get_tuning(tuning);
  uint8_t gyro_aim[2];
  steam_gyro_aim_settings(gyro_aim);
  uint8_t qol[2];
  steam_get_qol(qol);
  uint8_t hosts[2][6], active[6];
  unsigned selected;
  int host_error;
  bool host_rejected;
  phone_output_status(hosts, active, &selected, &host_error, &host_rejected);
  char host_text[3][18];
  for (unsigned i = 0; i < 3; ++i) {
    const uint8_t *mac = i < 2 ? hosts[i] : active;
    snprintf(host_text[i], sizeof(host_text[i]), "%02X:%02X:%02X:%02X:%02X:%02X",
             (unsigned)mac[0], (unsigned)mac[1], (unsigned)mac[2],
             (unsigned)mac[3], (unsigned)mac[4], (unsigned)mac[5]);
  }
  char response[2304];
  snprintf(response, sizeof(response),
           "{\"ip\":\"%s\",\"host\":\"%s.local\",\"saved\":%s,\"version\":\"%s\",\"paired\":%s,\"sequence\":%s,\"steam\":\"%s\",\"steam_rumble\":%s,\"steam_chime_auto\":%s,\"steam_chime_custom\":%s,\"steam_chime_tuning\":[%u,%d,%d,%u],\"steam_step\":\"%s\",\"steam_issue\":\"%s\",\"steam_advertisements\":%u,\"steam_rssi\":%d,\"steam_map\":\"%s\",\"steam_pressed\":%u,\"steam_macros\":[%u,%u,%u,%u],\"steam_macro_actions\":[%u,%u,%u,%u],\"steam_macro_slots\":%u,\"steam_active_pads\":[%u,%u],\"steam_left_swapped\":%s,\"steam_profile\":%u,\"steam_trackpad\":[%u,%u,%u],\"steam_trackpad_xy\":[%u,%u],\"steam_cycle_profiles\":%u,\"steam_cycle_chord\":%u,\"steam_has_peer\":%s,\"steam_paused\":%s,\"steam_input_ms\":%d,\"switch_report_ms\":%d,\"switch_buttons\":%u,\"steam_pad_modes\":[%u,%u,%u],\"steam_rumble_gain\":%u,\"steam_saved_address\":\"%s\",\"steam_failed_step\":\"%s\",\"steam_disconnect_reason\":%d,\"steam_gatt_error\":%d,\"steam_telemetry\":{\"chunks\":%u,\"buttons\":%u,\"extra_buttons\":%u,\"triggers\":[%u,%u],\"stick\":[%d,%d],\"left_pad\":[%d,%d],\"right_pad\":[%d,%d],\"accel\":[%d,%d,%d],\"gyro\":[%d,%d,%d],\"orientation\":[%d,%d,%d,%d],\"battery_percent\":%d,\"battery_mv\":%d,\"motion_mode\":%u},\"steam_gyro_aim\":[%u,%u],\"steam_qol\":[%u,%u],\"steam_input_test\":%s,\"output_hosts\":[\"%s\",\"%s\"],\"output_host\":\"%s\",\"output_selected\":%u,\"output_auth_error\":%d,\"output_host_rejected\":%s,\"firmware_trial\":%s,\"firmware_rollback\":%s,\"heap_internal_free\":%u,\"heap_internal_largest\":%u,\"heap_internal_minimum\":%u}",
           ip, hostname, saved ? "true" : "false",
           esp_app_get_description()->version,
           phone_switch_connected() ? "true" : "false",
           sequence_active ? "true" : "false", steam_status(),
           steam_rumble_enabled() ? "true" : "false",
           steam_jingle_autoplay() ? "true" : "false", steam_jingle_custom() ? "true" : "false",
           (unsigned)tuning[0], (int)tuning[1] - 24, (int)tuning[2] - 24, (unsigned)tuning[3],
           steam.step, steam.issue, steam.advertisements, steam.rssi, mapping, pressed, chords[0], chords[1], chords[2], chords[3],
           actions[0], actions[1], actions[2], actions[3], macro_slots,
           (unsigned)active_modes[0], (unsigned)active_modes[1], steam_left_swapped() ? "true" : "false", steam_profile(),
           (unsigned)trackpad[0], (unsigned)trackpad[1], (unsigned)trackpad[2],
           position & 255, position >> 8, cycle_profiles, cycle_chord,
           steam_has_peer() ? "true" : "false", steam_reconnect_paused() ? "true" : "false",
           steam_input_age(), switch_age, switch_buttons,
           (unsigned)modes[0], (unsigned)modes[1], (unsigned)modes[2], steam_rumble_gain(), peer_text, steam.failed_step, steam.disconnect_reason, steam.gatt_error,
           (unsigned)telemetry.chunks, (unsigned)telemetry.raw_buttons, (unsigned)telemetry.extra_buttons,
           (unsigned)telemetry.triggers[0], (unsigned)telemetry.triggers[1],
           telemetry.stick[0], telemetry.stick[1], telemetry.left_pad[0], telemetry.left_pad[1],
           telemetry.right_pad[0], telemetry.right_pad[1], telemetry.accel[0], telemetry.accel[1], telemetry.accel[2],
           telemetry.gyro[0], telemetry.gyro[1], telemetry.gyro[2], telemetry.orientation[0],
           telemetry.orientation[1], telemetry.orientation[2], telemetry.orientation[3],
           telemetry.battery_percent, telemetry.battery_mv, telemetry.motion_mode,
           (unsigned)gyro_aim[0], (unsigned)gyro_aim[1],
           (unsigned)qol[0], (unsigned)qol[1], testing ? "true" : "false",
           host_text[0], host_text[1], host_text[2], selected, host_error, host_rejected ? "true" : "false",
           firmware_trial() ? "true" : "false", previous_firmware() ? "true" : "false",
           (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
           (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t save_network(httpd_req_t *req) {
  // Two length bytes followed by UTF-8 SSID and password bytes.
  uint8_t body[97];
  size_t size = req->content_len;
  if (!management_request(req) || size < 2 || size > sizeof(body)) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid Wi-Fi settings");
  }
  if (!read_body(req, body, size)) return ESP_FAIL;
  size_t ssid_len = body[0];
  size_t password_len = body[1];
  if (ssid_len > 32 || password_len > 63 ||
      (password_len && (password_len < 8 || !ssid_len)) ||
      size != 2 + ssid_len + password_len ||
      memchr(body + 2, 0, size - 2)) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid SSID or password");
  }
  wifi_config_t config = {0};
  memcpy(config.sta.ssid, body + 2, ssid_len);
  memcpy(config.sta.password, body + 2 + ssid_len, password_len);
  config.sta.threshold.rssi = -127;
  if (password_len) config.sta.threshold.authmode = WIFI_AUTH_WPA_PSK;
  if (esp_wifi_set_config(WIFI_IF_STA, &config) != ESP_OK) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save Wi-Fi settings");
  }
  esp_err_t result = httpd_resp_send(req, "", 0);
  esp_wifi_disconnect();
  xTimerReset(reconnect_timer, 0);
  return result;
}

static esp_err_t pair_switch(httpd_req_t *req) {
  if (!management_request(req) || req->content_len != 0) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid pairing request");
  }
  if (phone_pair_switch() != ESP_OK) {
    return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not start pairing");
  }
  return httpd_resp_send(req, "", 0);
}

static bool read_update_data(httpd_req_t *req, uint8_t *buffer, size_t size) {
  unsigned timeouts = 0;
  size_t received = 0;
  while (received < size) {
    int count = httpd_req_recv(req, (char *)buffer + received, size - received);
    if (count == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 8) continue;
    if (count <= 0) return false;
    received += count;
    timeouts = 0;
  }
  return true;
}

static esp_err_t update_error(httpd_req_t *req, const char *stage, esp_err_t result) {
  char message[144];
  snprintf(message, sizeof(message), "Update failed during %s (%s). Running firmware was kept.",
           stage, esp_err_to_name(result));
  return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, message);
}

static esp_err_t install_image(httpd_req_t *req) {
  const esp_partition_t *target = esp_ota_get_next_update_partition(NULL);
  if (!management_request(req) || firmware_trial() || !target ||
      req->content_len < 4096 || req->content_len > target->size) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid PiShock firmware upload");
  }
  uint8_t buffer[1024];
  size_t remaining = req->content_len;
  size_t count = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
  if (!read_update_data(req, buffer, count)) {
    return update_error(req, "upload", ESP_ERR_TIMEOUT);
  }

  // ESP images begin with the image and first segment headers, then app metadata.
  esp_app_desc_t image;
  memcpy(&image, buffer + sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t),
         sizeof(image));
  const esp_app_desc_t *running = esp_app_get_description();
  if (buffer[0] != ESP_IMAGE_HEADER_MAGIC || image.magic_word != ESP_APP_DESC_MAGIC_WORD ||
      strncmp(image.project_name, running->project_name, sizeof(image.project_name)) ||
      strncmp(image.version, "pishock-ota-", sizeof("pishock-ota-") - 1)) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Select an OTA-enabled UARTSwitchCon app image");
  }

  esp_ota_handle_t update;
  esp_err_t result = esp_ota_begin(target, remaining, &update);
  if (result != ESP_OK) return update_error(req, "opening the inactive slot", result);
  const char *stage = "writing the inactive slot";
  for (;;) {
    result = esp_ota_write(update, buffer, count);
    if (result != ESP_OK) break;
    remaining -= count;
    if (!remaining) break;
    count = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
    if (!read_update_data(req, buffer, count)) {
      stage = "upload";
      result = ESP_ERR_TIMEOUT;
      break;
    }
  }
  if (result != ESP_OK) {
    esp_ota_abort(update);
    return update_error(req, stage, result);
  }
  esp_err_t verification = esp_ota_end(update);
  if (verification != ESP_OK) return update_error(req, "image verification", verification);
  result = esp_ota_set_boot_partition(target);
  if (result != ESP_OK) return update_error(req, "selecting the new boot slot", result);
  httpd_resp_send(req, "", 0);
  vTaskDelay(pdMS_TO_TICKS(500));
  esp_restart();
  return ESP_OK;
}

static esp_err_t install_update(httpd_req_t *req) {
  xSemaphoreTake(update_lock, portMAX_DELAY);
  const esp_err_t result = install_image(req);
  xSemaphoreGive(update_lock);
  return result;
}

static esp_err_t keep_firmware(httpd_req_t *req) {
  if (!management_request(req) || req->content_len) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid firmware confirmation");
  }
  xSemaphoreTake(update_lock, portMAX_DELAY);
  const esp_err_t result = firmware_trial() ? esp_ota_mark_app_valid_cancel_rollback() : ESP_OK;
  xSemaphoreGive(update_lock);
  if (result != ESP_OK) return update_error(req, "confirming firmware", result);
  return httpd_resp_send(req, "", 0);
}

static esp_err_t rollback_firmware(httpd_req_t *req) {
  if (!management_request(req) || req->content_len) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid rollback request");
  }
  xSemaphoreTake(update_lock, portMAX_DELAY);
  const esp_partition_t *slot = previous_firmware();
  const esp_err_t result = slot ? esp_ota_set_boot_partition(slot) : ESP_ERR_NOT_FOUND;
  if (result != ESP_OK) {
    xSemaphoreGive(update_lock);
    return update_error(req, "selecting the previous slot", result);
  }
  httpd_resp_send(req, "", 0);
  vTaskDelay(pdMS_TO_TICKS(500));
  esp_restart();
  return ESP_OK;
}

static esp_err_t espnow_discovery(httpd_req_t *req) {
  if (!tunnel_task || !local_request(req))
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "ESP-NOW unavailable");
  if (req->method == HTTP_POST) {
    char value;
    if (!management_request(req) || req->content_len != 1 ||
        !read_body(req, &value, 1) || (value != '0' && value != '1'))
      return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Send 0 or 1");
    xSemaphoreTake(tunnel_lock, portMAX_DELAY);
    espnow_status = ESP_OK;
    espnow_requested = value == '1';
    xSemaphoreGive(tunnel_lock);
    xTaskNotifyGive(tunnel_task);
    return httpd_resp_send(req, "", 0);
  }
  char response[96];
  xSemaphoreTake(tunnel_lock, portMAX_DELAY);
  snprintf(response, sizeof(response), "{\"enabled\":%s,\"result\":\"%s\"}",
       espnow_requested ? "true" : "false", esp_err_to_name(espnow_status));
  xSemaphoreGive(tunnel_lock);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, response, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t enter_phoneless_mode(httpd_req_t *req) {
  if (!management_request(req) || !tunnel_task || firmware_trial()) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
        "Phoneless play unavailable during an unconfirmed OTA trial");
  }
  xSemaphoreTake(tunnel_lock, portMAX_DELAY);
  const bool already_requested = phoneless_requested;
  xSemaphoreGive(tunnel_lock);
  if (already_requested) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Phoneless play already requested");
  char mode[7];
  const bool standby = req->content_len != 0;
  if (standby && (req->content_len != sizeof(mode) ||
      !read_body(req, (uint8_t *)mode, sizeof(mode)) || memcmp(mode, "standby", sizeof(mode)))) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid phoneless mode");
  }
  if (standby && (!steam_has_peer() || steam_reconnect_paused())) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Remember a Steam Controller and enable reconnect first");
  }
  const esp_err_t response = httpd_resp_send(req, "", 0);
  if (response != ESP_OK) return response;
  xSemaphoreTake(tunnel_lock, portMAX_DELAY);
  standby_requested = standby;
  phoneless_requested = true;
  xSemaphoreGive(tunnel_lock);
  xTaskNotifyGive(tunnel_task);
  return ESP_OK;
}

void phone_start(void) {
  input_queue = xQueueCreate(1, 7);
  input_lock = xSemaphoreCreateMutex();
  profile_lock = xSemaphoreCreateMutex();
  if (!input_queue || !input_lock || !profile_lock) return;
  load_macros(steam_profile(), macros);
  load_shortcut();
  phone_load_hosts();
  if (profile_chord && enabled_profiles) ensure_profile_worker();
  if (standby_session && esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER) {
    xTaskCreate(standby_worker, "standby", 3072, NULL, 2, NULL);
    return;
  }
  standby_session = false;
  update_lock = xSemaphoreCreateMutex();
  reconnect_timer = xTimerCreate("join-wifi", pdMS_TO_TICKS(4000), pdFALSE, NULL, reconnect);
  if (!update_lock || !reconnect_timer) return;
  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  sta_netif = esp_netif_create_default_wifi_sta();
  esp_netif_create_default_wifi_ap();
  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_FLASH));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
  wifi_config_t config = {
    .ap = {
      .ssid = "UARTSwitchCon",
      .password = "SwitchCon2023",
      .channel = 6,
      .max_connection = 1,
      .authmode = WIFI_AUTH_WPA2_PSK,
    },
  };
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &config));
  uint8_t mac[6];
  if (esp_wifi_get_mac(WIFI_IF_STA, mac) == ESP_OK) {
    snprintf(hostname, sizeof(hostname), "uartswitchcon-%02x%02x%02x", mac[3], mac[4], mac[5]);
  }
  ESP_ERROR_CHECK(esp_netif_set_hostname(sta_netif, hostname));
  ESP_ERROR_CHECK(esp_wifi_start());
  start_discovery();

  httpd_handle_t server = NULL;
  httpd_config_t http = HTTPD_DEFAULT_CONFIG();
  http.stack_size = 6144;
  http.max_uri_handlers = 18;
  http.recv_wait_timeout = 1;
  http.send_wait_timeout = 1;
  ESP_ERROR_CHECK(httpd_start(&server, &http));
  controller_server = server;
  const httpd_uri_t page = {.uri = "/", .method = HTTP_GET, .handler = show_controller};
  const httpd_uri_t input = {.uri = "/input", .method = HTTP_POST, .handler = receive_input};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &page));
  const httpd_uri_t api = {.uri = "/api/v1", .method = HTTP_GET, .handler = api_info};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &api));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &input));
  const httpd_uri_t macro = {.uri = "/sequence", .method = HTTP_POST, .handler = start_sequence};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &macro));
  const httpd_uri_t vice_city = {
    .uri = "/vice-city.txt", .method = HTTP_GET, .handler = show_cheats,
    .user_ctx = (void *)vice_city_txt,
  };
  const httpd_uri_t san_andreas = {
    .uri = "/san-andreas.txt", .method = HTTP_GET, .handler = show_cheats,
    .user_ctx = (void *)san_andreas_txt,
  };
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &vice_city));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &san_andreas));

  const httpd_uri_t status = {.uri = "/status", .method = HTTP_GET, .handler = network_status};
  const httpd_uri_t wifi = {.uri = "/wifi", .method = HTTP_POST, .handler = save_network};
  const httpd_uri_t pair = {.uri = "/pair", .method = HTTP_POST, .handler = pair_switch};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &status));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &wifi));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &pair));
  const httpd_uri_t steam = {.uri = "/steam", .method = HTTP_POST, .handler = steam_control};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &steam));
  const httpd_uri_t update = {.uri = "/update", .method = HTTP_POST, .handler = install_update};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &update));
  const httpd_uri_t keep = {.uri = "/keep-firmware", .method = HTTP_POST, .handler = keep_firmware};
  const httpd_uri_t rollback = {.uri = "/rollback", .method = HTTP_POST, .handler = rollback_firmware};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &keep));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &rollback));
  tunnel_lock = xSemaphoreCreateMutex();
  if (tunnel_lock) {
    nvs_handle_t storage;
    uint8_t enabled = 0;
    if (nvs_open("tailnet", NVS_READONLY, &storage) == ESP_OK) {
      nvs_get_u8(storage, "enabled", &enabled);
      nvs_close(storage);
    }
    tunnel_enabled = enabled != 0;
    if (xTaskCreate(tunnel_worker, "tailnet", 4096, NULL, 2, &tunnel_task) == pdPASS) {
      const httpd_uri_t get = {.uri = "/tailnet", .method = HTTP_GET, .handler = tunnel_control};
      const httpd_uri_t set = {.uri = "/tailnet", .method = HTTP_POST, .handler = tunnel_control};
      ESP_ERROR_CHECK(httpd_register_uri_handler(server, &get));
      ESP_ERROR_CHECK(httpd_register_uri_handler(server, &set));
      const httpd_uri_t phoneless = {.uri = "/phoneless", .method = HTTP_POST, .handler = enter_phoneless_mode};
      ESP_ERROR_CHECK(httpd_register_uri_handler(server, &phoneless));
      const httpd_uri_t espnow_get = {.uri = "/espnow", .method = HTTP_GET, .handler = espnow_discovery};
      const httpd_uri_t espnow_set = {.uri = "/espnow", .method = HTTP_POST, .handler = espnow_discovery};
      ESP_ERROR_CHECK(httpd_register_uri_handler(server, &espnow_get));
      ESP_ERROR_CHECK(httpd_register_uri_handler(server, &espnow_set));
    }
  }
}
#endif
