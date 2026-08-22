//
// UARTSwitchCon ESP32-C3 Wi-Fi -> UART bridge.
//
// Hosts a small web page (see index.html) over Wi-Fi and relays the
// button/stick state submitted by the browser to a separate
// ESP32-WROOM-32D board (running the firmware in ../../ESP32) over a wired
// UART link, using the same wire protocol as
// AVR/source/firmware/utils/client.py. The WROOM-32D is the only board that
// talks Bluetooth Classic HID to the Switch - this board never does, since
// the ESP32-C3 radio has no Bluetooth Classic hardware at all. See the
// top-level README for details on that split.
//

#include <string.h>

#include "cJSON.h"
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static const char *TAG = "uart_bridge";

// ---------------------------------------------------------------------
// Wire protocol constants - must match ESP32/source/firmware/main/main.c
// and AVR/source/firmware/utils/client.py exactly.
// ---------------------------------------------------------------------
#define COMMAND_SYNC_1 0x33
#define COMMAND_SYNC_2 0xCC
#define COMMAND_SYNC_START 0xFF

#define RESP_USB_ACK 0x90
#define RESP_SYNC_START 0xFF
#define RESP_SYNC_1 0xCC
#define RESP_SYNC_OK 0x33

#define A_DPAD_CENTER 0x08

static uint8_t crc8_ccitt_update(uint8_t inCrc, uint8_t inData) {
  uint8_t data = inCrc ^ inData;
  for (uint8_t i = 0; i < 8; i++) {
    if ((data & 0x80) != 0) {
      data = (uint8_t)((data << 1) ^ 0x07);
    } else {
      data <<= 1;
    }
  }
  return data;
}

// ---------------------------------------------------------------------
// Shared controller state, written by the HTTP handler, read by the
// UART sender task.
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
// UART link to the WROOM-32D.
// ---------------------------------------------------------------------
#define UART_LINK_NUM (CONFIG_UARTBRIDGE_UART_PORT_NUM)
#define UART_LINK_BAUD 19200

static void uart_link_init(void) {
  uart_config_t uart_config = {
      .baud_rate = UART_LINK_BAUD,
      .data_bits = UART_DATA_8_BITS,
      .parity = UART_PARITY_DISABLE,
      .stop_bits = UART_STOP_BITS_1,
      .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
      .source_clk = UART_SCLK_DEFAULT,
  };
  ESP_ERROR_CHECK(uart_param_config(UART_LINK_NUM, &uart_config));
  ESP_ERROR_CHECK(uart_set_pin(UART_LINK_NUM, CONFIG_UARTBRIDGE_UART_TX_PIN,
                               CONFIG_UARTBRIDGE_UART_RX_PIN, UART_PIN_NO_CHANGE,
                               UART_PIN_NO_CHANGE));
  ESP_ERROR_CHECK(uart_driver_install(UART_LINK_NUM, 256, 256, 0, NULL, 0));
  ESP_LOGI(TAG, "uart link on port %d, TX=GPIO%d RX=GPIO%d", UART_LINK_NUM,
           CONFIG_UARTBRIDGE_UART_TX_PIN, CONFIG_UARTBRIDGE_UART_RX_PIN);
}

// Reads a single byte with a short timeout. Returns -1 on timeout.
static int uart_link_read_byte(TickType_t timeout) {
  uint8_t b;
  int n = uart_read_bytes(UART_LINK_NUM, &b, 1, timeout);
  return (n == 1) ? b : -1;
}

static void uart_link_write_byte(uint8_t b) {
  uart_write_bytes(UART_LINK_NUM, (const char *)&b, 1);
}

// Sends a raw 8-byte packet (CRC appended), matching client.py's send_packet().
static bool uart_link_send_packet(const uint8_t packet[8]) {
  uint8_t bytes_out[9];
  memcpy(bytes_out, packet, 8);

  uint8_t crc = 0;
  for (int i = 0; i < 8; i++) crc = crc8_ccitt_update(crc, packet[i]);
  bytes_out[8] = crc;

  uart_flush_input(UART_LINK_NUM);
  uart_write_bytes(UART_LINK_NUM, (const char *)bytes_out, sizeof(bytes_out));

  int reply = uart_link_read_byte(pdMS_TO_TICKS(50));
  return reply == RESP_USB_ACK;
}

// Matches client.py's force_sync(): flush, then walk the vanilla handshake
// (0x33/0xCC) so the WROOM-32D lands in the simplified "SYNCED" input mode.
static bool uart_link_force_sync(void) {
  uint8_t flush[9];
  memset(flush, COMMAND_SYNC_START, sizeof(flush));
  uart_flush_input(UART_LINK_NUM);
  uart_write_bytes(UART_LINK_NUM, (const char *)flush, sizeof(flush));

  if (uart_link_read_byte(pdMS_TO_TICKS(200)) != RESP_SYNC_START) return false;

  uart_link_write_byte(COMMAND_SYNC_1);
  if (uart_link_read_byte(pdMS_TO_TICKS(200)) != RESP_SYNC_1) return false;

  uart_link_write_byte(COMMAND_SYNC_2);
  if (uart_link_read_byte(pdMS_TO_TICKS(200)) != RESP_SYNC_OK) return false;

  return true;
}

// Continuously relays the current controller_state_t to the WROOM-32D.
// Sends periodically regardless of whether the state changed - this keeps
// the link self-healing (a dropped byte just gets corrected on the next
// send) and mirrors how the WROOM-32D's own send_task free-runs.
static void uart_sender_task(void *pv) {
  bool synced = false;

  while (1) {
    if (!synced) {
      synced = uart_link_force_sync();
      if (!synced) {
        ESP_LOGW(TAG, "could not sync with WROOM-32D, retrying...");
        vTaskDelay(pdMS_TO_TICKS(500));
        continue;
      }
      ESP_LOGI(TAG, "synced with WROOM-32D");
    }

    controller_state_t snapshot;
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
    snapshot = s_state;
    xSemaphoreGive(s_state_mutex);

    // [high, low, dpad, left_x, left_y, right_x, right_y, vendor]
    uint8_t packet[8] = {
        (uint8_t)(snapshot.buttons >> 8),
        (uint8_t)(snapshot.buttons & 0xFF),
        snapshot.dpad,
        snapshot.lx,
        snapshot.ly,
        128,  // right stick unused by this bridge - always centered
        128,
        0x00,
    };

    if (!uart_link_send_packet(packet)) {
      ESP_LOGW(TAG, "no ACK from WROOM-32D, will resync");
      synced = false;
    }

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

  uart_link_init();
  wifi_init_sta();
  start_http_server();

  xTaskCreate(uart_sender_task, "uart_sender", 4096, NULL, 5, NULL);
}
