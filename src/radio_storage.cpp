#include "radio_storage.h"

#include <nvs.h>
#include <nvs_flash.h>
#include <stdio.h>
#include "idf_compat.h"
#include "radio_config.h"

// Ta sama przestrzeń nazw i klucze co w Arduino Preferences,
// dzięki czemu zapisane Wi-Fi, głośnik Bluetooth i lista stacji przeżywają migrację bez utraty danych.
static const char *NVS_NS = "webradio";

static std::string nvsReadStr(nvs_handle_t h, const char *key,
                              const char *defVal) {
  size_t len = 0;
  if (nvs_get_str(h, key, nullptr, &len) != ESP_OK || len == 0) {
    return defVal ? std::string(defVal) : std::string();
  }
  std::string out(len, '\0');
  if (nvs_get_str(h, key, &out[0], &len) != ESP_OK) {
    return defVal ? std::string(defVal) : std::string();
  }
  if (!out.empty() && out.back() == '\0') out.pop_back();
  return out;
}

static uint8_t nvsReadU8(nvs_handle_t h, const char *key, uint8_t defVal) {
  uint8_t v = defVal;
  if (nvs_get_u8(h, key, &v) != ESP_OK) return defVal;
  return v;
}

static int32_t nvsReadI32(nvs_handle_t h, const char *key, int32_t defVal) {
  int32_t v = defVal;
  if (nvs_get_i32(h, key, &v) != ESP_OK) return defVal;
  return v;
}

void RadioStorage::begin() {
  esp_err_t err = nvs_flash_init();
  if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
      err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
    nvs_flash_erase();
    nvs_flash_init();
  }

  nvs_handle_t h = 0;
  if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
    wifiSsid_ = nvsReadStr(h, "wifi_ssid", DEFAULT_WIFI_SSID);
    wifiPass_ = nvsReadStr(h, "wifi_pass", DEFAULT_WIFI_PASS);
    btName_ = nvsReadStr(h, "bt_name", DEFAULT_BT_SPEAKER);
    btMac_ = nvsReadStr(h, "bt_mac", "");
    volume_ = nvsReadU8(h, "volume", 70);
    if (volume_ > 100) volume_ = 70;
    stationIndex_ = (int)nvsReadI32(h, "st_idx", 0);
    nvs_close(h);
  } else {
    wifiSsid_ = DEFAULT_WIFI_SSID;
    wifiPass_ = DEFAULT_WIFI_PASS;
    btName_ = DEFAULT_BT_SPEAKER;
    btMac_ = "";
    volume_ = 70;
    stationIndex_ = 0;
  }

  loadStations();
  if (stationIndex_ < 0 || stationIndex_ >= (int)stations_.size()) {
    stationIndex_ = 0;
  }
}

void RadioStorage::saveWifi(const std::string &ssid, const std::string &pass) {
  wifiSsid_ = ssid;
  wifiPass_ = pass;
  nvs_handle_t h = 0;
  if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
    nvs_set_str(h, "wifi_ssid", wifiSsid_.c_str());
    nvs_set_str(h, "wifi_pass", wifiPass_.c_str());
    nvs_commit(h);
    nvs_close(h);
  }
}

void RadioStorage::saveBtTarget(const std::string &name,
                                const std::string &mac) {
  btName_ = name;
  btMac_ = mac;
  nvs_handle_t h = 0;
  if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
    nvs_set_str(h, "bt_name", btName_.c_str());
    nvs_set_str(h, "bt_mac", btMac_.c_str());
    nvs_commit(h);
    nvs_close(h);
  }
}

void RadioStorage::saveVolume(uint8_t vol) {
  if (vol > 100) vol = 100;
  volume_ = vol;
  nvs_handle_t h = 0;
  if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
    nvs_set_u8(h, "volume", volume_);
    nvs_commit(h);
    nvs_close(h);
  }
}

void RadioStorage::saveStationIndex(int idx) {
  if (idx < 0 || idx >= (int)stations_.size()) return;
  stationIndex_ = idx;
  nvs_handle_t h = 0;
  if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
    nvs_set_i32(h, "st_idx", (int32_t)stationIndex_);
    nvs_commit(h);
    nvs_close(h);
  }
}

void RadioStorage::loadStations() {
  stations_.clear();
  nvs_handle_t h = 0;
  if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
    resetDefaultStations();
    return;
  }

  uint8_t count = nvsReadU8(h, "st_cnt", 0);
  if (count == 0 || count > MAX_STATIONS) {
    nvs_close(h);
    resetDefaultStations();
    return;
  }

  for (uint8_t i = 0; i < count; ++i) {
    char keyN[12];
    char keyU[12];
    snprintf(keyN, sizeof(keyN), "stn_%u", i);
    snprintf(keyU, sizeof(keyU), "stu_%u", i);
    std::string name = nvsReadStr(h, keyN, "");
    std::string url = nvsReadStr(h, keyU, "");
    if (!name.empty() && !url.empty()) {
      stations_.push_back({name, url});
    }
  }
  nvs_close(h);

  if (stations_.empty()) {
    resetDefaultStations();
  }
}

void RadioStorage::persistStations() {
  nvs_handle_t h = 0;
  if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return;

  uint8_t count = (uint8_t)std::min((size_t)MAX_STATIONS, stations_.size());
  nvs_set_u8(h, "st_cnt", count);
  for (uint8_t i = 0; i < count; ++i) {
    char keyN[12];
    char keyU[12];
    snprintf(keyN, sizeof(keyN), "stn_%u", i);
    snprintf(keyU, sizeof(keyU), "stu_%u", i);
    nvs_set_str(h, keyN, stations_[i].name.c_str());
    nvs_set_str(h, keyU, stations_[i].url.c_str());
  }
  nvs_commit(h);
  nvs_close(h);
}

bool RadioStorage::addStation(const std::string &name, const std::string &url) {
  if (stations_.size() >= MAX_STATIONS) return false;
  std::string n = name;
  std::string u = url;
  strTrimInPlace(n);
  strTrimInPlace(u);
  if (n.empty() || !strStartsWith(u, "http://")) return false;
  stations_.push_back({n, u});
  persistStations();
  return true;
}

bool RadioStorage::removeStation(int index) {
  if (index < 0 || index >= (int)stations_.size() || stations_.size() <= 1) {
    return false;
  }
  stations_.erase(stations_.begin() + index);
  if (stationIndex_ >= (int)stations_.size()) {
    stationIndex_ = (int)stations_.size() - 1;
  }
  persistStations();
  saveStationIndex(stationIndex_);
  return true;
}

void RadioStorage::resetDefaultStations() {
  stations_.clear();
  for (size_t i = 0; i < DEFAULT_STATIONS_COUNT && i < MAX_STATIONS; ++i) {
    stations_.push_back({DEFAULT_STATIONS[i].name, DEFAULT_STATIONS[i].url});
  }
  stationIndex_ = 0;
  persistStations();
  saveStationIndex(0);
}
