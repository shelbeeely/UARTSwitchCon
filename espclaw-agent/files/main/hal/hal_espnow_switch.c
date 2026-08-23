/*
 * ESPClaw - hal/hal_espnow_switch.c
 * See hal_espnow_switch.h.
 */
#include "hal_espnow_switch.h"
#include "config.h"
#include "esp_log.h"
#include "esp_now.h"
#include "esp_wifi.h"
#include <stdio.h>
#include <string.h>

static const char *TAG = "hal_espnow_switch";

typedef struct {
  uint16_t buttons;
  uint8_t dpad;
  uint8_t lx;
  uint8_t ly;
} switch_state_t;

/* [buttons:u16, dpad:u8, lx:u8, ly:u8] - must match
 * ESP32/source/firmware/main/main.c's espnow_switch_packet_t exactly. */
typedef struct __attribute__((packed)) {
  uint16_t buttons;
  uint8_t dpad;
  uint8_t lx;
  uint8_t ly;
} espnow_switch_packet_t;

static switch_state_t s_state = {.buttons = 0, .dpad = SWITCH_DPAD_CENTER, .lx = 128, .ly = 128};
static uint8_t s_peer_mac[6];
static bool s_synced = false;

static void espnow_send_cb(const uint8_t *mac_addr, esp_now_send_status_t status) {
  if (status != ESP_NOW_SEND_SUCCESS) {
    ESP_LOGW(TAG, "send to WROOM-32D not ACKed at the link layer");
  }
}

static esp_err_t send_current(void) {
  if (!s_synced) return ESP_ERR_INVALID_STATE;

  espnow_switch_packet_t pkt = {
      .buttons = s_state.buttons,
      .dpad = s_state.dpad,
      .lx = s_state.lx,
      .ly = s_state.ly,
  };
  return esp_now_send(s_peer_mac, (const uint8_t *)&pkt, sizeof(pkt));
}

esp_err_t hal_espnow_switch_init(void) {
  if (s_synced) return ESP_OK;

  if (sscanf(CONFIG_ESPCLAW_SWITCH_ESPNOW_PEER_MAC,
             "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", &s_peer_mac[0], &s_peer_mac[1],
             &s_peer_mac[2], &s_peer_mac[3], &s_peer_mac[4],
             &s_peer_mac[5]) != 6) {
    ESP_LOGE(TAG, "ESPCLAW_SWITCH_ESPNOW_PEER_MAC is not set/valid - set it via "
                  "idf.py menuconfig to the WROOM-32D's MAC address (read from "
                  "its own boot log)");
    return ESP_ERR_INVALID_ARG;
  }

  esp_err_t err = esp_now_init();
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "esp_now_init failed: %s", esp_err_to_name(err));
    return err;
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
    return err;
  }

  uint8_t mac[6];
  esp_wifi_get_mac(WIFI_IF_STA, mac);
  ESP_LOGI(TAG, "ESP-NOW ready. This board's MAC: %02x:%02x:%02x:%02x:%02x:%02x "
                "(enter this as ESPNOW_PEER_MAC on the WROOM-32D side, if used)",
           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
  s_synced = true;
  return ESP_OK;
}

bool hal_espnow_switch_is_synced(void) {
  return s_synced;
}

esp_err_t hal_espnow_switch_set_buttons(uint16_t mask, bool pressed) {
  if (pressed) {
    s_state.buttons |= mask;
  } else {
    s_state.buttons &= (uint16_t)~mask;
  }
  return send_current();
}

esp_err_t hal_espnow_switch_set_dpad(uint8_t dpad) {
  s_state.dpad = dpad;
  return send_current();
}

esp_err_t hal_espnow_switch_set_stick(uint8_t x, uint8_t y) {
  s_state.lx = x;
  s_state.ly = y;
  return send_current();
}

esp_err_t hal_espnow_switch_resend(void) {
  return send_current();
}
