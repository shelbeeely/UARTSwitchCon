#ifdef UARTSWITCHCON_PHONE
#include <string.h>
#include "esp_event_loop.h"
#include "esp_http_server.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "tcpip_adapter.h"

extern const char controller_html[] asm("_binary_controller_html_start");
extern const char vice_city_txt[] asm("_binary_vice_city_txt_start");
extern const char san_andreas_txt[] asm("_binary_san_andreas_txt_start");
static QueueHandle_t input_queue;

static esp_err_t show_cheats(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  return httpd_resp_send(req, req->user_ctx, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t show_controller(httpd_req_t *req) {
  httpd_resp_set_type(req, "text/html");
  return httpd_resp_send(req, controller_html, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t receive_input(httpd_req_t *req) {
  char type[32];
  uint8_t input[3];
  if (req->content_len != sizeof(input) ||
      httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
      strcmp(type, "application/octet-stream") != 0) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid input");
  }
  size_t received = 0;
  while (received < sizeof(input)) {
    int count = httpd_req_recv(req, (char *)input + received, sizeof(input) - received);
    if (count <= 0) return ESP_FAIL;
    received += count;
  }
  if (input[2] > 8) {
    return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid direction");
  }
  xQueueOverwrite(input_queue, input);
  return httpd_resp_send(req, "", 0);
}

bool phone_read(uint8_t input[3]) {
  return input_queue && xQueueReceive(input_queue, input, 0) == pdTRUE;
}

static esp_err_t wifi_event(void *context, system_event_t *event) {
  return ESP_OK;
}

void phone_start(void) {
  input_queue = xQueueCreate(1, 3);
  if (!input_queue) return;
  tcpip_adapter_init();
  ESP_ERROR_CHECK(esp_event_loop_init(wifi_event, NULL));
  wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
  ESP_ERROR_CHECK(esp_wifi_init(&init));
  ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
  ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
  wifi_config_t config = {
    .ap = {
      .ssid = "UARTSwitchCon",
      .password = "SwitchCon2023",
      .channel = 6,
      .max_connection = 1,
      .authmode = WIFI_AUTH_WPA2_PSK,
    },
  };
  ESP_ERROR_CHECK(esp_wifi_set_config(ESP_IF_WIFI_AP, &config));
  ESP_ERROR_CHECK(esp_wifi_start());

  httpd_handle_t server = NULL;
  httpd_config_t http = HTTPD_DEFAULT_CONFIG();
  http.recv_wait_timeout = 1;
  http.send_wait_timeout = 1;
  ESP_ERROR_CHECK(httpd_start(&server, &http));
  const httpd_uri_t page = {.uri = "/", .method = HTTP_GET, .handler = show_controller};
  const httpd_uri_t input = {.uri = "/input", .method = HTTP_POST, .handler = receive_input};
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &page));
  ESP_ERROR_CHECK(httpd_register_uri_handler(server, &input));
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
}
#endif
