#include "wifi_lean.h"

#include <esp_event.h>
#include <esp_netif.h>
#include <esp_wifi.h>
#include <lwip/inet.h>
#include <lwip/netdb.h>
#include <stdio.h>
#include <string.h>
#include "idf_compat.h"

static bool gNetifInited = false;
static bool gWifiInited = false;
static bool gApMode = false;
static volatile bool gStaConnected = false;
static volatile bool gAutoReconnect = false;
static esp_netif_t *gStaNetif = nullptr;
static esp_netif_t *gApNetif = nullptr;
static char gIpStr[20] = "0.0.0.0";
static char gSsidStr[36] = "";

static void wifiEventHandler(void *arg, esp_event_base_t base, int32_t id,
                             void *data) {
  (void)arg;
  if (base == WIFI_EVENT) {
    if (id == WIFI_EVENT_STA_START) {
      esp_wifi_connect();
    } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
      gStaConnected = false;
      strcpy(gIpStr, "0.0.0.0");
      if (gAutoReconnect) {
        esp_wifi_connect();
      }
    }
  } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
    auto *ev = (ip_event_got_ip_t *)data;
    snprintf(gIpStr, sizeof(gIpStr), IPSTR, IP2STR(&ev->ip_info.ip));
    gStaConnected = true;
  }
}

static bool ensureWifiBaseInit() {
  if (!gNetifInited) {
    esp_err_t e1 = esp_netif_init();
    if (e1 != ESP_OK && e1 != ESP_ERR_INVALID_STATE) {
      printf("[WIFI] esp_netif_init err=%d\n", (int)e1);
      return false;
    }
    esp_err_t e2 = esp_event_loop_create_default();
    if (e2 != ESP_OK && e2 != ESP_ERR_INVALID_STATE) {
      printf("[WIFI] event_loop err=%d\n", (int)e2);
      return false;
    }
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID,
                                        &wifiEventHandler, nullptr, nullptr);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP,
                                        &wifiEventHandler, nullptr, nullptr);
    gNetifInited = true;
  }

  if (!gWifiInited) {
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    cfg.static_rx_buf_num = 4;
    cfg.dynamic_rx_buf_num = 12;
    cfg.tx_buf_type = 1;
    cfg.static_tx_buf_num = 0;
    cfg.dynamic_tx_buf_num = 12;
    cfg.rx_mgmt_buf_type = 1;
    cfg.rx_mgmt_buf_num = 3;
    cfg.csi_enable = 0;
    cfg.ampdu_rx_enable = 1;
    cfg.ampdu_tx_enable = 1;
    cfg.amsdu_tx_enable = 0;
    cfg.nvs_enable = 0;
    cfg.mgmt_sbuf_num = 8;
    cfg.espnow_max_encrypt_num = 0;

    esp_err_t err = esp_wifi_init(&cfg);
    if (err != ESP_OK) {
      printf("[WIFI] esp_wifi_init(lean) err=%d, probuje domyslne...\n", (int)err);
      cfg = WIFI_INIT_CONFIG_DEFAULT();
      cfg.nvs_enable = 0;
      err = esp_wifi_init(&cfg);
      if (err != ESP_OK) {
        printf("[WIFI] esp_wifi_init fallback err=%d\n", (int)err);
        return false;
      }
    }
    esp_wifi_set_storage(WIFI_STORAGE_RAM);
    gWifiInited = true;
  }
  return true;
}

bool wifiLeanStartSta(const char *ssid, const char *pass, const char *hostname,
                      uint32_t timeoutMs) {
  if (!ssid || ssid[0] == '\0') return false;
  if (!ensureWifiBaseInit()) return false;

  gApMode = false;
  gStaConnected = false;
  gAutoReconnect = true;
  strncpy(gSsidStr, ssid, sizeof(gSsidStr) - 1);
  gSsidStr[sizeof(gSsidStr) - 1] = '\0';

  if (!gStaNetif) {
    gStaNetif = esp_netif_create_default_wifi_sta();
    if (gStaNetif && hostname && hostname[0]) {
      esp_netif_set_hostname(gStaNetif, hostname);
    }
  }

  wifi_config_t wcfg = {};
  strncpy((char *)wcfg.sta.ssid, ssid, sizeof(wcfg.sta.ssid) - 1);
  if (pass) strncpy((char *)wcfg.sta.password, pass, sizeof(wcfg.sta.password) - 1);
  wcfg.sta.threshold.authmode =
      (pass && pass[0]) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
  wcfg.sta.pmf_cfg.capable = true;
  wcfg.sta.pmf_cfg.required = false;

  esp_wifi_set_mode(WIFI_MODE_STA);
  esp_wifi_set_config(WIFI_IF_STA, &wcfg);
  esp_wifi_start();
  esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
  esp_wifi_set_max_tx_power(78);

  printf("[WIFI] Laczenie (ESP-IDF) z siecia '%s'...\n", ssid);
  uint32_t start = idfMillis();
  while (!gStaConnected && idfMillis() - start < timeoutMs) {
    idfDelayMs(250);
    printf(".");
  }
  printf("\n");

  if (gStaConnected) {
    printf("[WIFI] Polaczono! IP: %s (RSSI: %d dBm)\n", gIpStr, wifiLeanGetRssi());
    return true;
  }

  printf("[WIFI] Nie udalo sie polaczyc w zadanym czasie.\n");
  gAutoReconnect = false;
  esp_wifi_stop();
  return false;
}

bool wifiLeanStartAp(const char *ssid, const char *pass) {
  if (!ensureWifiBaseInit()) return false;

  gApMode = true;
  gStaConnected = false;
  gAutoReconnect = false;
  strncpy(gSsidStr, ssid ? ssid : "ESP32-Radio", sizeof(gSsidStr) - 1);
  gSsidStr[sizeof(gSsidStr) - 1] = '\0';

  if (!gApNetif) {
    gApNetif = esp_netif_create_default_wifi_ap();
  }

  wifi_config_t wcfg = {};
  strncpy((char *)wcfg.ap.ssid, gSsidStr, sizeof(wcfg.ap.ssid) - 1);
  wcfg.ap.ssid_len = (uint8_t)strlen(gSsidStr);
  if (pass && strlen(pass) >= 8) {
    strncpy((char *)wcfg.ap.password, pass, sizeof(wcfg.ap.password) - 1);
    wcfg.ap.authmode = WIFI_AUTH_WPA_WPA2_PSK;
  } else {
    wcfg.ap.authmode = WIFI_AUTH_OPEN;
  }
  wcfg.ap.max_connection = 2;
  wcfg.ap.channel = 1;

  esp_wifi_set_mode(WIFI_MODE_AP);
  esp_wifi_set_config(WIFI_IF_AP, &wcfg);
  esp_wifi_start();

  strcpy(gIpStr, "192.168.4.1");
  return true;
}

bool wifiLeanIsConnected() { return gStaConnected; }
bool wifiLeanIsApMode() { return gApMode; }
std::string wifiLeanGetIp() { return std::string(gIpStr); }
std::string wifiLeanGetSsid() { return std::string(gSsidStr); }

int wifiLeanGetRssi() {
  if (!gStaConnected || gApMode) return 0;
  static uint32_t sLastRssiMs = 0;
  static int sCachedRssi = 0;
  uint32_t now = idfMillis();
  if (sCachedRssi != 0 && (now - sLastRssiMs < 10000)) {
    return sCachedRssi;
  }
  wifi_ap_record_t info = {};
  if (esp_wifi_sta_get_ap_info(&info) == ESP_OK) {
    sCachedRssi = info.rssi;
    sLastRssiMs = now;
    return sCachedRssi;
  }
  return sCachedRssi;
}

bool wifiLeanResolveHost(const char *host, uint32_t *outIpv4NetOrder) {
  if (!host || !outIpv4NetOrder) return false;
  in_addr_t direct = inet_addr(host);
  if (direct != IPADDR_NONE) {
    *outIpv4NetOrder = (uint32_t)direct;
    return true;
  }
  struct addrinfo hints = {};
  hints.ai_family = AF_INET;
  hints.ai_socktype = SOCK_STREAM;
  struct addrinfo *res = nullptr;
  if (lwip_getaddrinfo(host, nullptr, &hints, &res) != 0 || !res) {
    return false;
  }
  auto *sin = (struct sockaddr_in *)res->ai_addr;
  *outIpv4NetOrder = sin->sin_addr.s_addr;
  lwip_freeaddrinfo(res);
  return true;
}
