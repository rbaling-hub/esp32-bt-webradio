#pragma once

#include <stdint.h>
#include <string>
#include <vector>
#include "audio_buffer.h"

struct BtDiscoveredDevice {
  std::string name;
  std::string mac;
  int8_t rssi = -100;
  bool isAudio = false;
};

enum class BtState : uint8_t {
  Uninitialized = 0,
  Idle,
  Scanning,
  Connecting,
  Connected,
  Streaming
};

class BtAudioSource {
 public:
  bool begin(AudioRingBuffer *ringBuffer, const char *deviceName);
  void loop();

  bool startScan();
  bool isScanning() const;
  std::vector<BtDiscoveredDevice> getDiscoveredDevices() const;

  bool connectByMac(const std::string &macStr,
                    const std::string &displayName = "");
  bool connectByName(const std::string &speakerName);
  void disconnect();

  void setVolume(uint8_t percent);
  uint8_t getVolume() const { return volumePercent_; }
  void setMuted(bool muted) { muted_ = muted; }
  bool isMuted() const { return muted_; }

  BtState getState() const { return state_; }
  std::string getStateText() const;
  std::string getConnectedName() const { return targetName_; }
  std::string getConnectedMac() const;
  bool isConnected() const {
    return state_ == BtState::Connected || state_ == BtState::Streaming;
  }
  uint32_t getAudioBytesSent() const { return audioBytesSent_; }
  uint32_t takeMaxBtGapMs() {
    uint32_t v = maxBtGapMs_;
    maxBtGapMs_ = 0;
    return v;
  }
  void setTestTone(bool on) { testTone_ = on; }
  bool isTestTone() const { return testTone_; }

  static bool parseMac(const std::string &macStr, uint8_t out[6]);
  static std::string formatMac(const uint8_t mac[6]);

 private:
  void handleGapEvent(uint32_t event, void *param);
  void handleA2dEvent(uint32_t event, void *param);
  int32_t handleDataRequest(uint8_t *data, int32_t len);

  void upsertDevice(const uint8_t bda[6], const std::string &name, int8_t rssi,
                    bool isAudio);

  AudioRingBuffer *ring_ = nullptr;
  volatile BtState state_ = BtState::Uninitialized;
  volatile uint8_t volumePercent_ = 70;
  volatile uint16_t gainQ8_ = 125;
  volatile bool muted_ = false;
  volatile bool scanning_ = false;
  volatile bool mediaReadyCheckPending_ = false;
  volatile bool testTone_ = false;
  volatile uint32_t audioBytesSent_ = 0;
  volatile uint32_t lastDataCbMs_ = 0;
  volatile uint32_t maxBtGapMs_ = 0;
  uint32_t tonePhaseQ16_ = 0;

  bool hasTargetMac_ = false;
  uint8_t targetMac_[6] = {0};
  std::string targetName_;
  bool pendingConnectByName_ = false;
  bool userDisconnected_ = false;
  uint32_t lastReconnectAttemptMs_ = 0;

  mutable portMUX_TYPE devMux_ = portMUX_INITIALIZER_UNLOCKED;
  std::vector<BtDiscoveredDevice> devices_;

  static BtAudioSource *instance_;
};
