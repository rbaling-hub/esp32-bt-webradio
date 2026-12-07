#pragma once

#include <stdint.h>
#include <string>
#include "audio_buffer.h"

struct tcp_pcb;
struct pbuf;

enum class StreamState : uint8_t {
  Stopped = 0,
  Connecting,
  Buffering,
  Playing,
  Error
};

class RadioStream {
 public:
  void initIram();
  bool begin(AudioRingBuffer *ringBuffer);
  void loop();

  void play(const std::string &url, const std::string &stationName);
  void stop();

  StreamState getState() const { return state_; }
  std::string getStateText() const;
  std::string getCurrentUrl() const { return targetUrl_; }
  std::string getStationName() const { return stationName_; }
  std::string getNowPlaying() const { return nowPlaying_; }
  std::string getLastError() const { return lastError_; }
  int getSampleRate() const { return sampleRate_; }
  int getBitrateKbps() const { return bitrateKbps_; }
  uint32_t getDecodedFrames() const { return decodedFrames_; }
  uint8_t getMp3BufferPercent() const;
  uint32_t takeMaxNetGapMs() {
    uint32_t v = maxNetGapMs_;
    maxNetGapMs_ = 0;
    return v;
  }
  uint32_t takeMaxDecMs() {
    uint32_t v = maxDecMs_;
    maxDecMs_ = 0;
    return v;
  }
  bool isPlaying() const {
    return state_ == StreamState::Playing || state_ == StreamState::Buffering ||
           state_ == StreamState::Connecting;
  }

 private:
  enum class RxPhase : uint8_t {
    Idle = 0,
    Connecting,
    Headers,
    Body,
    Redirect,
    Failed
  };

  static int8_t onTcpConnectedStatic(void *arg, struct tcp_pcb *tpcb,
                                     int8_t err);
  static int8_t onTcpRecvStatic(void *arg, struct tcp_pcb *tpcb,
                                struct pbuf *p, int8_t err);
  static void onTcpErrStatic(void *arg, int8_t err);

  int8_t onTcpConnected(struct tcp_pcb *tpcb, int8_t err);
  int8_t onTcpRecv(struct tcp_pcb *tpcb, struct pbuf *p, int8_t err);
  void onTcpErr(int8_t err);

  size_t processHeaderBytesLocked(const uint8_t *data, size_t len);
  void processBodyBytesLocked(const uint8_t *data, size_t len);
  void dropOldestMp3Locked(size_t dropBytes);
  void updateTcpWindowLocked();

  bool allocDecoder();
  void freeDecoder();
  void pumpDramToIram();
  size_t totalMp3Buffered() const { return mp3Count_ + (iramMp3Words_ * 4); }
  size_t totalMp3Capacity() const;
  void closeSocket();
  bool connectHttp(const std::string &url, int depth = 0);
  void fillAudioBuffer();
  void handlePcmFrame(int samprate, int channels, int bitrateKbps,
                      const int16_t *pcm, size_t frames);
  void pushStereo44k(const int16_t *stereoSamples, size_t frames);
  void parseIcyMeta(const char *meta, size_t len);

  AudioRingBuffer *ring_ = nullptr;
  struct tcp_pcb *pcb_ = nullptr;
  volatile RxPhase rxPhase_ = RxPhase::Idle;
  volatile bool sockClosed_ = true;
  volatile bool eofReached_ = false;
  volatile bool netPausedFull_ = false;
  bool gotStatusLine_ = false;
  int httpStatus_ = 0;
  size_t hdrLineLen_ = 0;

  StreamState state_ = StreamState::Stopped;
  bool wantPlay_ = false;
  bool reconnectFlag_ = false;
  uint32_t nextRetryMs_ = 0;
  volatile uint32_t lastDataMs_ = 0;
  uint32_t lastRingWriteMs_ = 0;

  int metaint_ = 0;
  int bytesUntilMeta_ = 0;
  int metaRemaining_ = 0;
  int metaTotal_ = 0;
  int metaPos_ = 0;
  volatile bool metaReady_ = false;
  size_t metaPendingLen_ = 0;

  size_t inLen_ = 0;
  size_t dramRingCap_ = 0;
  volatile size_t mp3Head_ = 0;
  volatile size_t mp3Tail_ = 0;
  volatile size_t mp3Count_ = 0;
  size_t iramMp3CapWords_ = 0;
  volatile size_t iramMp3Head_ = 0;
  volatile size_t iramMp3Tail_ = 0;
  volatile size_t iramMp3Words_ = 0;
  uint32_t bufStartMs_ = 0;
  uint32_t burstCheckMs_ = 0;
  uint32_t lastWndRetryMs_ = 0;
  volatile uint32_t burstBytes250_ = 0;
  volatile uint32_t burstDrainedTotal_ = 0;
  volatile bool prebufDone_ = false;
  volatile uint32_t maxNetGapMs_ = 0;
  uint32_t maxDecMs_ = 0;

  int sampleRate_ = 0;
  int bitrateKbps_ = 0;
  uint32_t decodedFrames_ = 0;

  std::string targetUrl_;
  std::string stationName_;
  std::string nowPlaying_;
  std::string lastError_;

  uint32_t resamplePosQ16_ = 0;
  int16_t prevL_ = 0;
  int16_t prevR_ = 0;
  int lastSrcRate_ = 0;
};
