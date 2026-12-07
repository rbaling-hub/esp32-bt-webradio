#include "bt_audio.h"

#include <esp_a2dp_api.h>
#include <esp_a2dp_legacy_api.h>
#include <esp_bt.h>
#include <esp_bt_defs.h>
#include <esp_bt_main.h>
#include <esp_gap_bt_api.h>
#include <math.h>
#include <stdio.h>
#include "idf_compat.h"

BtAudioSource *BtAudioSource::instance_ = nullptr;

bool BtAudioSource::parseMac(const std::string &macStr, uint8_t out[6]) {
  unsigned int b[6];
  if (sscanf(macStr.c_str(), "%x:%x:%x:%x:%x:%x", &b[0], &b[1], &b[2], &b[3],
             &b[4], &b[5]) != 6) {
    return false;
  }
  for (int i = 0; i < 6; ++i) out[i] = (uint8_t)b[i];
  return true;
}

std::string BtAudioSource::formatMac(const uint8_t mac[6]) {
  char buf[18];
  snprintf(buf, sizeof(buf), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1],
           mac[2], mac[3], mac[4], mac[5]);
  return std::string(buf);
}

void BtAudioSource::setVolume(uint8_t percent) {
  if (percent > 100) percent = 100;
  volumePercent_ = percent;
  uint32_t scaled = ((uint32_t)percent * (uint32_t)percent * 256UL) / 10000UL;
  if (percent > 0 && scaled == 0) scaled = 1;
  if (scaled > 256) scaled = 256;
  gainQ8_ = (uint16_t)scaled;
}

std::string BtAudioSource::getStateText() const {
  switch (state_) {
    case BtState::Uninitialized:
      return "Nieaktywny";
    case BtState::Idle:
      return "Rozlaczony";
    case BtState::Scanning:
      return "Skanowanie...";
    case BtState::Connecting:
      return "Laczenie...";
    case BtState::Connected:
      return "Polaczony";
    case BtState::Streaming:
      return "Odtwarzanie BT";
  }
  return "Nieznany";
}

std::string BtAudioSource::getConnectedMac() const {
  if (!hasTargetMac_) return "";
  return formatMac(targetMac_);
}

bool BtAudioSource::begin(AudioRingBuffer *ringBuffer, const char *deviceName) {
  ring_ = ringBuffer;
  instance_ = this;

  // Zwolnij pamięć BLE (w trybie BR_EDR_ONLY bezpiecznie zwróci ESP_ERR_NOT_FOUND lub OK)
  esp_bt_controller_mem_release(ESP_BT_MODE_BLE);

  esp_bt_controller_config_t btCfg = BT_CONTROLLER_INIT_CONFIG_DEFAULT();
  esp_err_t err = esp_bt_controller_init(&btCfg);
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    printf("[BT] esp_bt_controller_init failed: %d\n", (int)err);
    return false;
  }
  err = esp_bt_controller_enable(ESP_BT_MODE_CLASSIC_BT);
  if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
    printf("[BT] esp_bt_controller_enable(CLASSIC_BT) failed: %d\n", (int)err);
    return false;
  }

  esp_bluedroid_config_t bdCfg = BT_BLUEDROID_INIT_CONFIG_DEFAULT();
  if (esp_bluedroid_get_status() == ESP_BLUEDROID_STATUS_UNINITIALIZED) {
    err = esp_bluedroid_init_with_cfg(&bdCfg);
    if (err != ESP_OK) {
      printf("[BT] bluedroid_init failed: %d\n", (int)err);
      return false;
    }
  }
  if (esp_bluedroid_get_status() != ESP_BLUEDROID_STATUS_ENABLED) {
    err = esp_bluedroid_enable();
    if (err != ESP_OK) {
      printf("[BT] bluedroid_enable failed: %d\n", (int)err);
      return false;
    }
  }

  esp_bt_gap_set_device_name(deviceName);

  esp_bt_io_cap_t iocap = ESP_BT_IO_CAP_NONE;
  esp_bt_gap_set_security_param(ESP_BT_SP_IOCAP_MODE, &iocap, sizeof(iocap));

  esp_bt_pin_type_t pinType = ESP_BT_PIN_TYPE_VARIABLE;
  esp_bt_pin_code_t pinCode;
  esp_bt_gap_set_pin(pinType, 0, pinCode);

  esp_bt_gap_register_callback(
      [](esp_bt_gap_cb_event_t ev, esp_bt_gap_cb_param_t *p) {
        if (BtAudioSource::instance_) {
          BtAudioSource::instance_->handleGapEvent((uint32_t)ev, p);
        }
      });

  esp_a2d_register_callback(
      [](esp_a2d_cb_event_t ev, esp_a2d_cb_param_t *p) {
        if (BtAudioSource::instance_) {
          BtAudioSource::instance_->handleA2dEvent((uint32_t)ev, p);
        }
      });

  esp_a2d_source_register_data_callback(
      [](uint8_t *data, int32_t len) -> int32_t {
        if (BtAudioSource::instance_) {
          return BtAudioSource::instance_->handleDataRequest(data, len);
        }
        if (data && len > 0) memset(data, 0, (size_t)len);
        return len;
      });

  err = esp_a2d_source_init();
  if (err != ESP_OK) {
    printf("[BT] a2d_source_init failed: %d\n", (int)err);
    return false;
  }

  esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
  state_ = BtState::Idle;
  printf("[BT] A2DP Source (ESP-IDF BR/EDR-only) zainicjalizowany.\n");
  return true;
}

bool BtAudioSource::startScan() {
  if (state_ == BtState::Uninitialized) return false;
  if (scanning_) return true;

  portENTER_CRITICAL(&devMux_);
  devices_.clear();
  portEXIT_CRITICAL(&devMux_);

  esp_err_t err =
      esp_bt_gap_start_discovery(ESP_BT_INQ_MODE_GENERAL_INQUIRY, 8, 0);
  if (err == ESP_OK) {
    scanning_ = true;
    if (!isConnected()) state_ = BtState::Scanning;
    printf("[BT] Rozpoczeto skanowanie urzadzen Bluetooth...\n");
    return true;
  }
  printf("[BT] start_discovery failed: %d\n", (int)err);
  return false;
}

bool BtAudioSource::isScanning() const { return scanning_; }

std::vector<BtDiscoveredDevice> BtAudioSource::getDiscoveredDevices() const {
  std::vector<BtDiscoveredDevice> copy;
  portENTER_CRITICAL(&devMux_);
  copy = devices_;
  portEXIT_CRITICAL(&devMux_);
  return copy;
}

bool BtAudioSource::connectByMac(const std::string &macStr,
                                 const std::string &displayName) {
  uint8_t mac[6];
  if (!parseMac(macStr, mac)) return false;

  if (scanning_) {
    esp_bt_gap_cancel_discovery();
    scanning_ = false;
    idfDelayMs(300);
  }
  if (isConnected() || state_ == BtState::Connecting) {
    esp_a2d_source_disconnect(targetMac_);
    idfDelayMs(250);
  }

  memcpy(targetMac_, mac, 6);
  hasTargetMac_ = true;
  pendingConnectByName_ = false;
  userDisconnected_ = false;
  if (!displayName.empty()) {
    targetName_ = displayName;
  } else if (targetName_.empty()) {
    targetName_ = macStr;
  }

  state_ = BtState::Connecting;
  lastReconnectAttemptMs_ = idfMillis();
  printf("[BT] Laczenie z %s (%s), freeHeap=%lu...\n", targetName_.c_str(),
         formatMac(targetMac_).c_str(), (unsigned long)idfFreeDram());
  esp_err_t err = esp_a2d_source_connect(targetMac_);
  printf("[BT] esp_a2d_source_connect() -> %d\n", (int)err);
  if (err != ESP_OK) {
    state_ = BtState::Idle;
  }
  return err == ESP_OK;
}

bool BtAudioSource::connectByName(const std::string &speakerName) {
  std::string trimmed = speakerName;
  strTrimInPlace(trimmed);
  if (trimmed.empty()) return false;

  uint8_t mac[6];
  if (parseMac(trimmed, mac)) {
    return connectByMac(trimmed, trimmed);
  }

  auto list = getDiscoveredDevices();
  for (const auto &d : list) {
    if (strEqualsIgnoreCase(d.name, trimmed)) {
      return connectByMac(d.mac, d.name);
    }
  }

  targetName_ = trimmed;
  hasTargetMac_ = false;
  pendingConnectByName_ = true;
  userDisconnected_ = false;
  printf("[BT] Szukanie glosnika po nazwie: %s\n", targetName_.c_str());
  return startScan();
}

void BtAudioSource::disconnect() {
  userDisconnected_ = true;
  pendingConnectByName_ = false;
  if (scanning_) {
    esp_bt_gap_cancel_discovery();
    scanning_ = false;
  }
  if (hasTargetMac_ && (isConnected() || state_ == BtState::Connecting)) {
    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_SUSPEND);
    esp_a2d_source_disconnect(targetMac_);
  }
  state_ = BtState::Idle;
}

void BtAudioSource::loop() {
  if (state_ == BtState::Uninitialized) return;

  if (mediaReadyCheckPending_) {
    mediaReadyCheckPending_ = false;
    esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY);
  }

  if (state_ == BtState::Connecting &&
      idfMillis() - lastReconnectAttemptMs_ >= 20000) {
    printf("[BT] Timeout laczenia A2DP (20 s) - reset stanu.\n");
    if (hasTargetMac_) esp_a2d_source_disconnect(targetMac_);
    state_ = BtState::Idle;
    userDisconnected_ = true;
    lastReconnectAttemptMs_ = idfMillis();
  }

  if (!userDisconnected_ && !scanning_ && hasTargetMac_ &&
      state_ == BtState::Idle) {
    uint32_t now = idfMillis();
    if (now - lastReconnectAttemptMs_ >= 60000) {
      lastReconnectAttemptMs_ = now;
      userDisconnected_ = true;
      state_ = BtState::Connecting;
      printf("[BT] Ponowne laczenie z %s...\n", formatMac(targetMac_).c_str());
      esp_a2d_source_connect(targetMac_);
    }
  }
}

void BtAudioSource::upsertDevice(const uint8_t bda[6], const std::string &name,
                                 int8_t rssi, bool isAudio) {
  std::string mac = formatMac(bda);
  portENTER_CRITICAL(&devMux_);
  bool found = false;
  for (auto &d : devices_) {
    if (d.mac == mac) {
      if (!name.empty()) d.name = name;
      if (rssi > -100) d.rssi = rssi;
      if (isAudio) d.isAudio = true;
      found = true;
      break;
    }
  }
  if (!found && devices_.size() < 20) {
    devices_.push_back({!name.empty() ? name : mac, mac, rssi, isAudio});
  }
  portEXIT_CRITICAL(&devMux_);
}

void BtAudioSource::handleGapEvent(uint32_t event, void *rawParam) {
  auto ev = (esp_bt_gap_cb_event_t)event;
  auto *param = (esp_bt_gap_cb_param_t *)rawParam;

  switch (ev) {
    case ESP_BT_GAP_DISC_RES_EVT: {
      std::string devName;
      int8_t rssi = -100;
      uint32_t cod = 0;

      for (int i = 0; i < param->disc_res.num_prop; ++i) {
        auto &prop = param->disc_res.prop[i];
        if (prop.type == ESP_BT_GAP_DEV_PROP_BDNAME && prop.val &&
            prop.len > 0) {
          devName.assign((const char *)prop.val, (size_t)prop.len);
        } else if (prop.type == ESP_BT_GAP_DEV_PROP_EIR && prop.val) {
          uint8_t nameLen = 0;
          uint8_t *eirName = esp_bt_gap_resolve_eir_data(
              (uint8_t *)prop.val, ESP_BT_EIR_TYPE_CMPL_LOCAL_NAME, &nameLen);
          if (!eirName) {
            eirName = esp_bt_gap_resolve_eir_data(
                (uint8_t *)prop.val, ESP_BT_EIR_TYPE_SHORT_LOCAL_NAME,
                &nameLen);
          }
          if (eirName && nameLen > 0) {
            devName.assign((const char *)eirName, nameLen);
          }
        } else if (prop.type == ESP_BT_GAP_DEV_PROP_RSSI && prop.val) {
          rssi = *(int8_t *)prop.val;
        } else if (prop.type == ESP_BT_GAP_DEV_PROP_COD && prop.val) {
          cod = *(uint32_t *)prop.val;
        }
      }

      bool isAudio = false;
      if (esp_bt_gap_is_valid_cod(cod)) {
        uint32_t srvc = esp_bt_gap_get_cod_srvc(cod);
        uint32_t major = esp_bt_gap_get_cod_major_dev(cod);
        isAudio = ((srvc & ESP_BT_COD_SRVC_RENDERING) != 0) ||
                  ((srvc & ESP_BT_COD_SRVC_AUDIO) != 0) ||
                  (major == ESP_BT_COD_MAJOR_DEV_AV);
      }

      upsertDevice(param->disc_res.bda, devName, rssi, isAudio);

      if (devName.empty() && isAudio) {
        esp_bt_gap_read_remote_name(param->disc_res.bda);
      }

      if (pendingConnectByName_ && !devName.empty() &&
          strEqualsIgnoreCase(devName, targetName_)) {
        printf("[BT] Znaleziono glosnik '%s' (%s)!\n", devName.c_str(),
               formatMac(param->disc_res.bda).c_str());
        memcpy(targetMac_, param->disc_res.bda, 6);
        hasTargetMac_ = true;
        pendingConnectByName_ = false;
        scanning_ = false;
        esp_bt_gap_cancel_discovery();
        state_ = BtState::Connecting;
        esp_a2d_source_connect(targetMac_);
      }
      break;
    }

    case ESP_BT_GAP_READ_REMOTE_NAME_EVT: {
      if (param->read_rmt_name.stat == ESP_BT_STATUS_SUCCESS) {
        std::string rname((const char *)param->read_rmt_name.rmt_name);
        upsertDevice(param->read_rmt_name.bda, rname, -100, true);
        if (pendingConnectByName_ && strEqualsIgnoreCase(rname, targetName_)) {
          memcpy(targetMac_, param->read_rmt_name.bda, 6);
          hasTargetMac_ = true;
          pendingConnectByName_ = false;
          scanning_ = false;
          esp_bt_gap_cancel_discovery();
          state_ = BtState::Connecting;
          esp_a2d_source_connect(targetMac_);
        }
      }
      break;
    }

    case ESP_BT_GAP_DISC_STATE_CHANGED_EVT: {
      if (param->disc_st_chg.state == ESP_BT_GAP_DISCOVERY_STOPPED) {
        scanning_ = false;
        if (state_ == BtState::Scanning) {
          state_ = BtState::Idle;
        }
        printf("[BT] Skanowanie zakonczone. Wykryto urzadzen: %u\n",
               (unsigned)getDiscoveredDevices().size());
      }
      break;
    }

    case ESP_BT_GAP_AUTH_CMPL_EVT:
      printf("[BT][GAP] AUTH_CMPL stat=%d name=%s\n",
             (int)param->auth_cmpl.stat,
             (const char *)param->auth_cmpl.device_name);
      break;

    case ESP_BT_GAP_CFM_REQ_EVT:
      printf("[BT][GAP] CFM_REQ num=%lu -> auto-accept\n",
             (unsigned long)param->cfm_req.num_val);
      esp_bt_gap_ssp_confirm_reply(param->cfm_req.bda, true);
      break;

    case ESP_BT_GAP_KEY_NOTIF_EVT:
      printf("[BT][GAP] KEY_NOTIF passkey=%lu\n",
             (unsigned long)param->key_notif.passkey);
      break;

    case ESP_BT_GAP_KEY_REQ_EVT:
      printf("[BT][GAP] KEY_REQ -> passkey 0\n");
      esp_bt_gap_ssp_passkey_reply(param->key_req.bda, true, 0);
      break;

    case ESP_BT_GAP_PIN_REQ_EVT: {
      printf("[BT][GAP] PIN_REQ -> 0000\n");
      esp_bt_pin_code_t pin = {'0', '0', '0', '0'};
      esp_bt_gap_pin_reply(param->pin_req.bda, true, 4, pin);
      break;
    }

    case ESP_BT_GAP_ACL_CONN_CMPL_STAT_EVT:
      printf("[BT][GAP] ACL_CONN_CMPL stat=%d mac=%s\n",
             (int)param->acl_conn_cmpl_stat.stat,
             formatMac(param->acl_conn_cmpl_stat.bda).c_str());
      break;

    case ESP_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:
      printf("[BT][GAP] ACL_DISCONN reason=%d mac=%s\n",
             (int)param->acl_disconn_cmpl_stat.reason,
             formatMac(param->acl_disconn_cmpl_stat.bda).c_str());
      if (state_ == BtState::Connecting) {
        state_ = BtState::Idle;
        lastReconnectAttemptMs_ = idfMillis();
      }
      break;

    default:
      break;
  }
}

void BtAudioSource::handleA2dEvent(uint32_t event, void *rawParam) {
  auto ev = (esp_a2d_cb_event_t)event;
  auto *param = (esp_a2d_cb_param_t *)rawParam;

  switch (ev) {
    case ESP_A2D_PROF_STATE_EVT:
      printf("[BT][A2D] PROF_STATE=%d\n", (int)param->a2d_prof_stat.init_state);
      break;

    case ESP_A2D_CONNECTION_STATE_EVT: {
      auto st = param->conn_stat.state;
      printf("[BT][A2D] CONN_STATE=%d disc_rsn=%d mtu=%u\n", (int)st,
             (int)param->conn_stat.disc_rsn,
             (unsigned)param->conn_stat.audio_mtu);
      if (st == ESP_A2D_CONNECTION_STATE_CONNECTED) {
        memcpy(targetMac_, param->conn_stat.remote_bda, 6);
        hasTargetMac_ = true;
        state_ = BtState::Connected;
        mediaReadyCheckPending_ = true;
        esp_bt_gap_set_scan_mode(ESP_BT_NON_CONNECTABLE,
                                 ESP_BT_NON_DISCOVERABLE);
        printf("[BT] A2DP polaczono z %s\n", formatMac(targetMac_).c_str());
      } else if (st == ESP_A2D_CONNECTION_STATE_DISCONNECTED) {
        state_ = BtState::Idle;
        lastReconnectAttemptMs_ = idfMillis();
        esp_bt_gap_set_scan_mode(ESP_BT_CONNECTABLE, ESP_BT_NON_DISCOVERABLE);
        printf("[BT] A2DP rozlaczono.\n");
      } else if (st == ESP_A2D_CONNECTION_STATE_CONNECTING) {
        state_ = BtState::Connecting;
      }
      break;
    }

    case ESP_A2D_AUDIO_CFG_EVT:
      printf("[BT][A2D] AUDIO_CFG codec_type=%d\n",
             (int)param->audio_cfg.mcc.type);
      break;

    case ESP_A2D_MEDIA_CTRL_ACK_EVT:
      printf("[BT][A2D] MEDIA_CTRL_ACK cmd=%d status=%d\n",
             (int)param->media_ctrl_stat.cmd,
             (int)param->media_ctrl_stat.status);
      if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_CHECK_SRC_RDY &&
          param->media_ctrl_stat.status == ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
        printf("[BT] Start strumienia A2DP (MEDIA_CTRL_START)...\n");
        esp_a2d_media_ctrl(ESP_A2D_MEDIA_CTRL_START);
      } else if (param->media_ctrl_stat.cmd == ESP_A2D_MEDIA_CTRL_START &&
                 param->media_ctrl_stat.status ==
                     ESP_A2D_MEDIA_CTRL_ACK_SUCCESS) {
        state_ = BtState::Streaming;
        printf("[BT] A2DP streaming aktywny!\n");
      }
      break;

    case ESP_A2D_AUDIO_STATE_EVT:
      printf("[BT][A2D] AUDIO_STATE=%d\n", (int)param->audio_stat.state);
      if (param->audio_stat.state == ESP_A2D_AUDIO_STATE_STARTED) {
        state_ = BtState::Streaming;
      } else if (isConnected()) {
        state_ = BtState::Connected;
      }
      break;

    default:
      break;
  }
}

int32_t BtAudioSource::handleDataRequest(uint8_t *data, int32_t len) {
  if (len < 0 || data == nullptr) {
    lastDataCbMs_ = 0;
    return 0;
  }
  if (len == 0) return 0;

  uint32_t now = idfMillis();
  if (lastDataCbMs_ != 0) {
    uint32_t gap = now - lastDataCbMs_;
    if (gap > maxBtGapMs_) maxBtGapMs_ = gap;
  }
  lastDataCbMs_ = now;

  if (testTone_) {
    static int16_t sineLut[256];
    static bool lutReady = false;
    if (!lutReady) {
      for (int i = 0; i < 256; ++i) {
        sineLut[i] =
            (int16_t)(sinf((2.0f * 3.14159265f * i) / 256.0f) * 14000.0f);
      }
      lutReady = true;
    }
    int16_t *out = (int16_t *)data;
    size_t frames = (size_t)len / 4;
    uint32_t ph = tonePhaseQ16_;
    uint16_t g = muted_ ? 0 : gainQ8_;
    for (size_t i = 0; i < frames; ++i) {
      int32_t s = ((int32_t)sineLut[(ph >> 16) & 255] * (int32_t)g) >> 8;
      out[i * 2] = (int16_t)s;
      out[i * 2 + 1] = (int16_t)s;
      ph += 167392UL;
    }
    tonePhaseQ16_ = ph;
  } else if (ring_) {
    ring_->readWithVolume(data, (size_t)len, gainQ8_, muted_);
  } else {
    memset(data, 0, (size_t)len);
  }
  audioBytesSent_ = audioBytesSent_ + (uint32_t)len;
  return len;
}
