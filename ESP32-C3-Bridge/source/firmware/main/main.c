//
// UARTSwitchCon ESP32-C3 Wi-Fi -> ESP-NOW bridge.
//
// Hosts a small web page (see index.html) over Wi-Fi and relays the
// button/stick state submitted by the browser to a separate
// ESP32-WROOM-32D board (running the firmware in ../../ESP32) wirelessly
// over ESP-NOW - no wire between the two boards. The WROOM-32D is the only
// board that talks Bluetooth Classic HID to the Switch - this board never
// does, since the ESP32-C3 radio has no Bluetooth Classic hardware at all.
// See the top-level README for details on that split.
//

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "espnow_bridge";

#define A_DPAD_CENTER 0x08

// ---------------------------------------------------------------------
// Shared controller state, written by the HTTP handler, read by the
// ESP-NOW sender task.
// ---------------------------------------------------------------------
typedef struct {
  uint16_t buttons;
  uint8_t dpad;
  uint8_t lx;
  uint8_t ly;
} controller_state_t;

static controller_state_t s_state = {.buttons = 0, .dpad = A_DPAD_CENTER, .lx = 128, .ly = 128};
static SemaphoreHandle_t s_state_mutex;

// ---------------------------------------------------------------------
// Wi-Fi (station) setup - standard ESP-IDF wifi-station pattern.
// ---------------------------------------------------------------------
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT BIT1

static EventGroupHandle_t s_wifi_event_group;
static int s_retry_num = 0;

static void wifi_event_handler(void *arg, esp_event_base_t event_base,
                               int32_t event_id, void *event_data) {
  if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
    esp_wifi_connect();
  } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
    if (s_retry_num < CONFIG_UARTBRIDGE_WIFI_MAXIMUM_RETRY) {
      esp_wifi_connect();
      s_retry_num++;
      ESP_LOGI(TAG, "retrying wifi connect (%d/%d)", s_retry_num,
               CONFIG_UARTBRIDGE_WIFI_MAXIMUM_RETRY);
    } else {
      xEventGroupSetBits(s_wifi_event_group, WIFI_FAIL_BIT);
    }
  } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
    ip_event_got_ip_t *event = (ip_event_got_ip_t *)event_data;
    ESP_LOGI(TAG, "got ip: " IPSTR, IP2STR(&event->ip_info.ip));
    s_retry_num = 0;
    xEventGroupSetBits(s_wifi_event_group, WIFI_CONNECTED_BIT);
  }
}

// Blocks until Wi-Fi is connected (or gives up after CONFIG_UARTBRIDGE_WIFI_MAXIMUM_RETRY).
static void wifi_init_sta(void) {
  s_wifi_event_group = xEventGroupCreate();

  ESP_ERROR_CHECK(esp_netif_init());
  ESP_ERROR_CHECK(esp_event_loop_create_default());
  esp_netif_create_default_wifi_sta();

  wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&cfg));

  ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                             &wifi_event_handler, NULL));
  ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                             &wifi_event_handler, NULL));

  wifi_config_t wifi_config = {
      .sta =
          {
              .ssid = CONFIG_UARTBRIDGE_WIFI_SSID,
              .password = CONFIG_UARTBRIDGE_WIFI_PASSWORD,
              .threshold.authmode = WIFI_AUTH_WPA2_PSK,
          },
  };
  if (strlen(CONFIG_UARTBRIDGE_WIFI_PASSWORD) == 0) {
    wifi_config.sta.threshold.authmode = WIFI_AUTH_OPEN;
  }

  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
  ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
  ESP_ERROR_CHECK(esp_wifi_start());

  ESP_LOGI(TAG, "connecting to SSID '%s'...", CONFIG_UARTBRIDGE_WIFI_SSID);
  EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group, WIFI_CONNECTED_BIT | WIFI_FAIL_BIT,
                                         pdFALSE, pdFALSE, portMAX_DELAY);

  if (bits & WIFI_CONNECTED_BIT) {
    ESP_LOGI(TAG, "wifi connected");
  } else {
    ESP_LOGE(TAG, "failed to connect to '%s' after %d retries, rebooting",
             CONFIG_UARTBRIDGE_WIFI_SSID, CONFIG_UARTBRIDGE_WIFI_MAXIMUM_RETRY);
    vTaskDelay(pdMS_TO_TICKS(2000));
    esp_restart();
  }
}

// ---------------------------------------------------------------------
// ESP-NOW link to the WROOM-32D. Packet layout matches
// ESP32/source/firmware/main/main.c's espnow_switch_packet_t exactly -
// [buttons:u16, dpad:u8, lx:u8, ly:u8], same bit meanings as
// AVR/source/firmware/utils/client.py's BTN_*/A_DPAD_* constants.
// ---------------------------------------------------------------------
typedef struct __attribute__((packed)) {
  uint16_t buttons;
  uint8_t dpad;
  uint8_t lx;
  uint8_t ly;
} espnow_switch_packet_t;

static uint8_t s_peer_mac[6];
static volatile bool s_peer_configured = false;

static void espnow_send_cb(const uint8_t *mac_addr, esp_now_send_status_t status) {
  if (status != ESP_NOW_SEND_SUCCESS) {
    ESP_LOGW(TAG, "send to WROOM-32D not ACKed at the link layer");
  }
}

// Parses ESPNOW_PEER_MAC, brings up ESP-NOW, and registers the WROOM-32D as
// a peer. Returns false (logging why) if the MAC is missing/malformed - the
// sender task keeps retrying every 2s, so fixing ESPNOW_PEER_MAC via
// menuconfig and reflashing is all that's needed to recover.
static bool espnow_link_init(void) {
  if (sscanf(CONFIG_UARTBRIDGE_ESPNOW_PEER_MAC, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx",
             &s_peer_mac[0], &s_peer_mac[1], &s_peer_mac[2], &s_peer_mac[3],
             &s_peer_mac[4], &s_peer_mac[5]) != 6) {
    ESP_LOGE(TAG, "ESPNOW_PEER_MAC is not set/valid - set it via idf.py menuconfig "
                  "to the WROOM-32D's MAC address (read from its own boot log)");
    return false;
  }

  esp_err_t err = esp_now_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "esp_now_init failed: %s", esp_err_to_name(err));
    return false;
  }
  ESP_ERROR_CHECK(esp_now_register_send_cb(espnow_send_cb));

  esp_now_peer_info_t peer = {0};
  memcpy(peer.peer_addr, s_peer_mac, 6);
  peer.channel = 0;  // use whatever channel this STA is already on
  peer.ifidx = WIFI_IF_STA;
  peer.encrypt = false;
  err = esp_now_add_peer(&peer);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "esp_now_add_peer failed: %s", esp_err_to_name(err));
    return false;
  }

  uint8_t mac[6];
  esp_wifi_get_mac(WIFI_IF_STA, mac);
  ESP_LOGI(TAG, "ESP-NOW ready. This board's MAC: %02x:%02x:%02x:%02x:%02x:%02x "
                "(enter this as ESPNOW_PEER_MAC on the WROOM-32D side, if used)",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  s_peer_configured = true;
  return true;
}

// Continuously relays the current controller_state_t to the WROOM-32D.
// Sends periodically regardless of whether the state changed - this keeps
// the link self-healing (a dropped packet just gets corrected on the next
// send) and mirrors how the WROOM-32D's own send_task free-runs.
static void espnow_sender_task(void *pv) {
  while (!s_peer_configured) {
    if (espnow_link_init()) break;
    vTaskDelay(pdMS_TO_TICKS(2000));
  }

  while (1) {
    controller_state_t snapshot;
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    snapshot = s_state;
    xSemaphoreGive(s_state_mutex);

    espnow_switch_packet_t pkt = {
        .buttons = snapshot.buttons,
        .dpad = snapshot.dpad,
        .lx = snapshot.lx,
        .ly = snapshot.ly,
    };
    esp_now_send(s_peer_mac, (const uint8_t *)&pkt, sizeof(pkt));

    vTaskDelay(pdMS_TO_TICKS(30));
  }
}

// ---------------------------------------------------------------------
// HTTP server.
// ---------------------------------------------------------------------
extern const uint8_t index_html_start[] asm("_binary_index_html_start");
extern const uint8_t index_html_end[] asm("_binary_index_html_end");

static esp_err_t root_get_handler(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html");
  size_t len = index_html_end - index_html_start;
  return httpd_resp_send(req, (const char *)index_html_start, len);
}

static uint8_t clamp_u8(int v) {
  if (v < 0) return 0;
  if (v > 255) return 255;
  return (uint8_t)v;
}

static esp_err_t input_post_handler(httpd_req_t *req) {
  if (req->content_len <= 0 || req->content_len > 512) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "bad content length");
    return ESP_FAIL;
  }

  char buf[513];  // +1 for the NUL terminator below (content_len is capped at 512)
  int received = 0;
  while (received < req->content_len) {
    int r = httpd_req_recv(req, buf + received, req->content_len - received);
    if (r <= 0) {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "recv failed");
      return ESP_FAIL;
    }
    received += r;
  }
  buf[received] = '\0';

  cJSON *root = cJSON_ParseWithLength(buf, received);
  if (root == NULL) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "invalid json");
    return ESP_FAIL;
  }

  cJSON *j_buttons = cJSON_GetObjectItemCaseSensitive(root, "buttons");
  cJSON *j_dpad = cJSON_GetObjectItemCaseSensitive(root, "dpad");
  cJSON *j_lx = cJSON_GetObjectItemCaseSensitive(root, "lx");
  cJSON *j_ly = cJSON_GetObjectItemCaseSensitive(root, "ly");

  xSemaphoreTake(s_state_mutex, portMAX_DELAY);
  if (cJSON_IsNumber(j_buttons)) s_state.buttons = (uint16_t)j_buttons->valueint & 0xFFFF;
  if (cJSON_IsNumber(j_dpad)) s_state.dpad = (uint8_t)(j_dpad->valueint & 0x0F);
  if (cJSON_IsNumber(j_lx)) s_state.lx = clamp_u8(j_lx->valueint);
  if (cJSON_IsNumber(j_ly)) s_state.ly = clamp_u8(j_ly->valueint);
  xSemaphoreGive(s_state_mutex);

  cJSON_Delete(root);

  httpd_resp_set_type(req, "text/plain");
  return httpd_resp_send(req, "OK", 2);
}

static void start_http_server(void) {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  httpd_handle_t server = NULL;
  ESP_ERROR_CHECK(httpd_start(&server, &config));

  httpd_uri_t root_uri = {.uri = "/", .method = HTTP_GET, .handler = root_get_handler};
  httpd_register_uri_handler(server, &root_uri);

  httpd_uri_t input_uri = {.uri = "/input", .method = HTTP_POST, .handler = input_post_handler};
  httpd_register_uri_handler(server, &input_uri);

  ESP_LOGI(TAG, "http server started");
}

// ---------------------------------------------------------------------
void app_main(void) {
  esp_err_t ret = nvs_flash_init();
  if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    ESP_ERROR_CHECK(nvs_flash_erase());
    ret = nvs_flash_init();
  }
  ESP_ERROR_CHECK(ret);

  s_state_mutex = xSemaphoreCreateMutex();

  wifi_init_sta();
  start_http_server();

  xTaskCreate(espnow_sender_task, "espnow_sender", 4096, NULL, 5, NULL);
}
