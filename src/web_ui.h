#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string>

#include "audio_buffer.h"
#include "bt_audio.h"
#include "radio_storage.h"
#include "radio_stream.h"

class RadioWebUI {
 public:
  void begin(RadioStorage *storage, BtAudioSource *bt, RadioStream *stream,
             AudioRingBuffer *ring, bool apMode);
  void loop();

 private:
  static std::string jsonEscape(const std::string &s);
  static std::string urlDecode(const std::string &s);
  static std::string getFormParam(const std::string &body, const char *key);

  static bool sendAll(int fd, const void *data, size_t len,
                      uint32_t maxDurationMs = 700);
  static bool sendStr(int fd, const char *s);
  static bool sendFmt(int fd, const char *fmt, ...);

  void sendText(int fd, int code, const char *ct, const char *body);
  void sendHtml(int fd);
  void sendStatus(int fd);
  void sendBtDevices(int fd);
  void handleRequest(int fd, const char *rawReq, size_t rawLen);
  void closePending();

  int listenFd_ = -1;
  int clientFd_ = -1;
  uint32_t clientSinceMs_ = 0;
  uint32_t lastAcceptPollMs_ = 0;
  RadioStorage *storage_ = nullptr;
  BtAudioSource *bt_ = nullptr;
  RadioStream *stream_ = nullptr;
  AudioRingBuffer *ring_ = nullptr;
  bool apMode_ = false;
};
