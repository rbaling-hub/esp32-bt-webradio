#include "radio_stream.h"

#include <esp_heap_caps.h>
#include <lwip/err.h>
#include <lwip/ip_addr.h>
#include <lwip/pbuf.h>
#include <lwip/priv/tcp_priv.h>
#include <lwip/tcp.h>
#include <lwip/tcpip.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "idf_compat.h"
#include "radio_config.h"
#include "wifi_lean.h"

#define MINIMP3_ONLY_MP3
#define MINIMP3_NO_SIMD
#define MINIMP3_IMPLEMENTATION
#include "minimp3.h"

// Czysty ESP-IDF (bez PSRAM cache workaroundów, bez BLE/IPv6/HFP/SPP):
// - Czysty 32-bitowy IRAM SRAM0 (< 0x400A0000): 12 KB PCM + 6 KB minimp3 + do 48 KB FIFO MP3 (0 B DRAM!)
// - DRAM: dynamicznie do 32 KB gMp3Ring (zapas >= 35 KB wolnego DRAM dla Wi-Fi/lwIP/BT!)
// - Łącznie ~60–75 KB bufora skompresowanego MP3 = 2.5–3.2 s na 192 kbps (Jedynka) oraz 4–4.8 s na 128 kbps!
mp3dec_scratch_t *g_minimp3_scratch = nullptr;
void (*g_minimp3_granule_cb)(int hz, int ch, int kbps, const int16_t *pcm,
                             int frames) = nullptr;

static RadioStream *gActiveStream = nullptr;
static mp3dec_t *gMp3Dec = nullptr;
static void *gIramBlockPerm = nullptr;
static float *gIramFloats = nullptr;
static bool gIramFloatsDynamic = false;
static uint32_t *gIramMp3Buf = nullptr;
static float *gGrbufDram = nullptr;
static uint8_t *gMp3InBuf = nullptr;
static uint8_t *gMp3Ring = nullptr;
static int16_t *gPcmOut = nullptr;
static int16_t gResampleChunk[128];

static char gMetaRaw[192];
static char gMetaPending[192];
static char gHdrLine[320];
static char gStatusLine[96];
static char gRedirectUrl[320];
static char gHttpOutReq[352];
static int gHttpOutReqLen = 0;

static constexpr size_t MP3_IN_BUF_SIZE = 1536;
static constexpr size_t MP3_PREBUF_BYTES = 28672;   // ~1.8 s @ 128 kbps / ~1.2 s @ 192 kbps pre-buffer przed startem
static constexpr uint16_t STREAM_TCP_WND = 14360;   // Natywne 10 x 1436 MSS (zgodne z CONFIG_LWIP_TCP_WND_DEFAULT=14360!)
static constexpr size_t MP3_IRAM_FLOATS = (15 * 2 * 32) + (2 * 9 * 32);
static constexpr size_t MP3_GRBUF_FLOATS = (2 * 576);
static constexpr size_t MP3_GRANULE_SAMPLES = (64 * 2);

size_t RadioStream::totalMp3Capacity() const {
  return dramRingCap_ + (iramMp3CapWords_ * 4);
}

uint8_t RadioStream::getMp3BufferPercent() const {
  size_t cap = totalMp3Capacity();
  if (cap == 0) return 0;
  uint32_t pct = (uint32_t)((totalMp3Buffered() * 100UL) / cap);
  return (pct > 100U) ? 100U : (uint8_t)pct;
}

void RadioStream::initIram() {
  if (gIramBlockPerm) return;

  // W czystym ESP-IDF bez SPIRAM_CACHE_WORKAROUND czysty SRAM0 (< 0x400A0000) ma ~50-65 KB!
  // Próbuj zaalokować 6144 B (minimp3) + do 48 KB (12288 słów 32-bit) bufora MP3 w SRAM0 (0 B DRAM!).
  for (int words = 12288; words >= 0; words -= 128) {
    size_t totalBytes = (MP3_IRAM_FLOATS + (size_t)words) * sizeof(uint32_t);
    void *cand =
        heap_caps_malloc(totalBytes, MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
    if (cand && AudioRingBuffer::isPureSram0(cand)) {
      gIramBlockPerm = cand;
      gIramFloats = (float *)cand;
      gIramFloatsDynamic = false;
      if (words > 0) {
        gIramMp3Buf = ((uint32_t *)cand) + MP3_IRAM_FLOATS;
        iramMp3CapWords_ = (size_t)words;
      } else {
        gIramMp3Buf = nullptr;
        iramMp3CapWords_ = 0;
      }
      iramMp3Head_ = 0;
      iramMp3Tail_ = 0;
      iramMp3Words_ = 0;
      printf(
          "[STREAM] Czysty IRAM SRAM0 OK @ %p: minimp3=%u B + mp3Fifo=%u B (0 B DRAM!)\n",
          cand, (unsigned)(MP3_IRAM_FLOATS * 4),
          (unsigned)(iramMp3CapWords_ * 4));
      return;
    }
    if (cand) heap_caps_free(cand);
  }
  printf(
      "[STREAM] Ostrzezenie: brak miejsca w czystym SRAM0 (uzyje fallbacku DRAM).\n");
}

bool RadioStream::allocDecoder() {
  if (gMp3Dec && g_minimp3_scratch && gIramFloats && gGrbufDram &&
      gMp3InBuf && gMp3Ring && gPcmOut) {
    mp3_zero_f32(gIramFloats, MP3_IRAM_FLOATS);
    memset(gGrbufDram, 0, MP3_GRBUF_FLOATS * sizeof(float));
    mp3dec_init(gMp3Dec);
    return true;
  }
  freeDecoder();

  if (!gIramBlockPerm) {
    gIramFloats = (float *)heap_caps_malloc(MP3_IRAM_FLOATS * sizeof(float),
                                            MALLOC_CAP_8BIT);
    gIramFloatsDynamic = (gIramFloats != nullptr);
  }

  // Dobierz rozmiar gMp3Ring w DRAM tak, aby zawsze zostawić >= 32 KB wolnego DRAM dla Wi-Fi/lwIP/BT,
  // wykorzystując wolną pamięć czystego ESP-IDF na ~72 KB DRAM + 4 KB IRAM = 76 KB bufora MP3 (~3.25 s @ 192 kbps)!
  size_t availDram = idfFreeDram();
  size_t wantRing = 49152;
  if (availDram > 57344) {
    size_t maxSafe = availDram - 40960;
    if (maxSafe > 73728) maxSafe = 73728;
    maxSafe &= ~(size_t)4095U;
    if (maxSafe >= 16384) wantRing = maxSafe;
  } else {
    wantRing = 16384;
  }
  for (size_t sz = wantRing; sz >= 12288; sz -= 4096) {
    gMp3Ring = (uint8_t *)heap_caps_malloc(sz, MALLOC_CAP_8BIT);
    if (gMp3Ring) {
      dramRingCap_ = sz;
      break;
    }
  }

  gGrbufDram = (float *)heap_caps_malloc(MP3_GRBUF_FLOATS * sizeof(float),
                                         MALLOC_CAP_8BIT);
  gPcmOut = (int16_t *)malloc(MP3_GRANULE_SAMPLES * sizeof(int16_t));
  g_minimp3_scratch = (mp3dec_scratch_t *)malloc(sizeof(mp3dec_scratch_t));
  gMp3InBuf = (uint8_t *)malloc(MP3_IN_BUF_SIZE);
  gMp3Dec = (mp3dec_t *)malloc(sizeof(mp3dec_t));

  if (!gIramFloats || !gMp3Ring || !gGrbufDram || !gPcmOut ||
      !g_minimp3_scratch || !gMp3InBuf || !gMp3Dec) {
    printf("[STREAM] OOM allocDecoder! heap=%lu maxblk=%lu\n",
           (unsigned long)idfFreeDram(), (unsigned long)idfMaxDramBlock());
    freeDecoder();
    return false;
  }

  gMp3Dec->qmf_state = gIramFloats;
  gMp3Dec->mdct_overlap = (float (*)[9 * 32])(gIramFloats + (15 * 2 * 32));
  g_minimp3_scratch->grbuf = (float (*)[576])gGrbufDram;
  mp3_zero_f32(gIramFloats, MP3_IRAM_FLOATS);
  memset(gGrbufDram, 0, MP3_GRBUF_FLOATS * sizeof(float));
  mp3dec_init(gMp3Dec);

  gActiveStream = this;
  g_minimp3_granule_cb = [](int hz, int ch, int kbps, const int16_t *pcm,
                            int frames) {
    if (gActiveStream && frames > 0) {
      gActiveStream->handlePcmFrame(hz, ch, kbps, pcm, (size_t)frames);
    }
  };

  printf(
      "[STREAM] minimp3 OK (SRAM0=%s, mp3Buf=%u+%u B [razem %u B], tcpWnd=%u B, heap=%lu, maxblk=%lu)\n",
      gIramBlockPerm ? "YES" : "NO", (unsigned)dramRingCap_,
      (unsigned)(iramMp3CapWords_ * 4), (unsigned)totalMp3Capacity(),
      (unsigned)STREAM_TCP_WND, (unsigned long)idfFreeDram(),
      (unsigned long)idfMaxDramBlock());
  return true;
}

void RadioStream::freeDecoder() {
  g_minimp3_granule_cb = nullptr;
  if (gMp3InBuf) { free(gMp3InBuf); gMp3InBuf = nullptr; }
  if (gMp3Ring) { heap_caps_free(gMp3Ring); gMp3Ring = nullptr; }
  dramRingCap_ = 0;
  if (gPcmOut) { free(gPcmOut); gPcmOut = nullptr; }
  if (gMp3Dec) { free(gMp3Dec); gMp3Dec = nullptr; }
  if (g_minimp3_scratch) { free(g_minimp3_scratch); g_minimp3_scratch = nullptr; }
  if (gGrbufDram) { heap_caps_free(gGrbufDram); gGrbufDram = nullptr; }
  if (gIramFloatsDynamic && gIramFloats) {
    heap_caps_free(gIramFloats);
    gIramFloats = nullptr;
    gIramFloatsDynamic = false;
  }
}

void RadioStream::closeSocket() {
  LOCK_TCPIP_CORE();
  if (pcb_) {
    struct tcp_pcb *p = pcb_;
    pcb_ = nullptr;
    tcp_arg(p, nullptr);
    tcp_recv(p, nullptr);
    tcp_err(p, nullptr);
    tcp_sent(p, nullptr);
    tcp_poll(p, nullptr, 0);
    tcp_abort(p);
  }
  sockClosed_ = true;
  rxPhase_ = RxPhase::Idle;
  UNLOCK_TCPIP_CORE();
}

bool RadioStream::begin(AudioRingBuffer *ringBuffer) {
  ring_ = ringBuffer;
  return true;
}

void RadioStream::play(const std::string &url, const std::string &stationName) {
  targetUrl_ = url;
  stationName_ = stationName;
  nowPlaying_.clear();
  lastError_.clear();
  wantPlay_ = true;
  reconnectFlag_ = true;
  nextRetryMs_ = 0;
}

void RadioStream::stop() {
  wantPlay_ = false;
  reconnectFlag_ = false;
  closeSocket();
  nowPlaying_.clear();
  lastError_.clear();
  sampleRate_ = 0;
  bitrateKbps_ = 0;
  decodedFrames_ = 0;
  inLen_ = 0;
  mp3Head_ = 0;
  mp3Tail_ = 0;
  mp3Count_ = 0;
  iramMp3Head_ = 0;
  iramMp3Tail_ = 0;
  iramMp3Words_ = 0;
  metaRemaining_ = 0;
  metaTotal_ = 0;
  metaPos_ = 0;
  metaReady_ = false;
  if (ring_) ring_->clear();
  freeDecoder();
  state_ = StreamState::Stopped;
}

std::string RadioStream::getStateText() const {
  switch (state_) {
    case StreamState::Stopped:
      return "Zatrzymane";
    case StreamState::Connecting:
      return "Laczenie ze stacja...";
    case StreamState::Buffering:
      return "Buforowanie...";
    case StreamState::Playing:
      return "Odtwarzanie";
    case StreamState::Error:
      return "Blad strumienia";
  }
  return "Nieznany";
}

static bool parseHttpUrl(const std::string &url, std::string &host,
                         uint16_t &port, std::string &path) {
  if (!strStartsWith(url, "http://")) return false;
  std::string rest = url.substr(7);
  size_t slash = rest.find('/');
  std::string hostPort = (slash != std::string::npos) ? rest.substr(0, slash) : rest;
  path = (slash != std::string::npos) ? rest.substr(slash) : "/";

  size_t colon = hostPort.find(':');
  if (colon != std::string::npos) {
    host = hostPort.substr(0, colon);
    int p = atoi(hostPort.substr(colon + 1).c_str());
    port = (p > 0 && p <= 65535) ? (uint16_t)p : 80;
  } else {
    host = hostPort;
    port = 80;
  }
  return !host.empty();
}

int8_t RadioStream::onTcpConnectedStatic(void *arg, struct tcp_pcb *tpcb,
                                         int8_t err) {
  if (!arg) return ERR_OK;
  return ((RadioStream *)arg)->onTcpConnected(tpcb, err);
}

int8_t RadioStream::onTcpRecvStatic(void *arg, struct tcp_pcb *tpcb,
                                    struct pbuf *p, int8_t err) {
  if (!arg) {
    if (p) pbuf_free(p);
    return ERR_OK;
  }
  return ((RadioStream *)arg)->onTcpRecv(tpcb, p, err);
}

void RadioStream::onTcpErrStatic(void *arg, int8_t err) {
  if (!arg) return;
  ((RadioStream *)arg)->onTcpErr(err);
}

void RadioStream::dropOldestMp3Locked(size_t dropBytes) {
  size_t dropWords = dropBytes / 4;
  if (dropWords == 0) return;

  if (gIramMp3Buf && iramMp3CapWords_ > 0 && iramMp3Words_ > 0) {
    size_t iw = iramMp3Words_;
    size_t w = (dropWords < iw) ? dropWords : iw;
    iramMp3Tail_ = (iramMp3Tail_ + w) % iramMp3CapWords_;
    iramMp3Words_ = iw - w;
    dropWords -= w;
    pumpDramToIram();
  }
  if (dropWords > 0 && dramRingCap_ > 0 && mp3Count_ >= 4) {
    size_t mc = mp3Count_;
    size_t maxB = mc & ~(size_t)3U;
    size_t b = dropWords * 4;
    if (b > maxB) b = maxB;
    mp3Tail_ = (mp3Tail_ + b) % dramRingCap_;
    mp3Count_ = mc - b;
    pumpDramToIram();
  }
}

void RadioStream::updateTcpWindowLocked() {
  if (!pcb_ || sockClosed_) return;
  size_t freeBytes =
      gMp3Ring ? (totalMp3Capacity() - totalMp3Buffered()) : STREAM_TCP_WND;
  size_t safeFree = (freeBytes > 512) ? (freeBytes - 512) : 0;
  uint16_t targetWnd =
      (safeFree > STREAM_TCP_WND) ? STREAM_TCP_WND : (uint16_t)safeFree;

  if (targetWnd > pcb_->rcv_wnd) {
    // Silna histereza RFC 813 podczas normalnego grania: gdy okno spadło < 1 MSS,
    // nie otwieraj go po 2 KB (co prowokuje zero-window i 1.2s Persist Timer serwera przy
    // zgubionym ACK), tylko poczekaj aż zwolni się >= 8 616 B (6 x MSS) i otwórz szeroko naraz!
    if (prebufDone_ && pcb_->rcv_wnd < 1436 && targetWnd < 8616) {
      return;
    }
    pcb_->rcv_wnd = targetWnd;
    uint32_t wndInflation = tcp_update_rcv_ann_wnd(pcb_);
    uint32_t ackThresh = prebufDone_ ? 4308U : 1436U;
    if (wndInflation >= ackThresh ||
        (pcb_->rcv_ann_wnd >= STREAM_TCP_WND && wndInflation >= 1436)) {
      tcp_set_flags(pcb_, TF_ACK_NOW);
      tcp_output(pcb_);
    }
  }
}

int8_t RadioStream::onTcpConnected(struct tcp_pcb *tpcb, int8_t err) {
  if (tpcb != pcb_ || err != ERR_OK) {
    sockClosed_ = true;
    rxPhase_ = RxPhase::Failed;
    return ERR_OK;
  }

  updateTcpWindowLocked();

  err_t werr =
      tcp_write(pcb_, gHttpOutReq, (uint16_t)gHttpOutReqLen, TCP_WRITE_FLAG_COPY);
  if (werr != ERR_OK) {
    sockClosed_ = true;
    rxPhase_ = RxPhase::Failed;
    return ERR_OK;
  }
  tcp_output(pcb_);
  lastDataMs_ = idfMillis();
  rxPhase_ = RxPhase::Headers;
  return ERR_OK;
}

void RadioStream::onTcpErr(int8_t err) {
  (void)err;
  pcb_ = nullptr;
  sockClosed_ = true;
  if (rxPhase_ == RxPhase::Connecting || rxPhase_ == RxPhase::Headers) {
    rxPhase_ = RxPhase::Failed;
  }
}

size_t RadioStream::processHeaderBytesLocked(const uint8_t *data, size_t len) {
  for (size_t i = 0; i < len; ++i) {
    char c = (char)data[i];
    if (c == '\r') continue;
    if (c == '\n') {
      gHdrLine[hdrLineLen_] = '\0';
      if (!gotStatusLine_) {
        gotStatusLine_ = true;
        strncpy(gStatusLine, gHdrLine, sizeof(gStatusLine) - 1);
        gStatusLine[sizeof(gStatusLine) - 1] = '\0';
        const char *sp = strchr(gHdrLine, ' ');
        httpStatus_ = sp ? atoi(sp + 1) : 0;
      } else if (hdrLineLen_ == 0) {
        if (httpStatus_ >= 300 && httpStatus_ < 400 && gRedirectUrl[0] != '\0') {
          rxPhase_ = RxPhase::Redirect;
        } else if (httpStatus_ == 200) {
          bytesUntilMeta_ = metaint_;
          metaRemaining_ = 0;
          metaTotal_ = 0;
          metaPos_ = 0;
          rxPhase_ = RxPhase::Body;
        } else {
          rxPhase_ = RxPhase::Failed;
        }
        hdrLineLen_ = 0;
        return i + 1;
      } else {
        if (strncasecmp(gHdrLine, "location:", 9) == 0) {
          const char *v = gHdrLine + 9;
          while (*v == ' ' || *v == '\t') ++v;
          strncpy(gRedirectUrl, v, sizeof(gRedirectUrl) - 1);
          gRedirectUrl[sizeof(gRedirectUrl) - 1] = '\0';
          size_t rl = strlen(gRedirectUrl);
          while (rl > 0 &&
                 (gRedirectUrl[rl - 1] == ' ' || gRedirectUrl[rl - 1] == '\t')) {
            gRedirectUrl[--rl] = '\0';
          }
        } else if (strncasecmp(gHdrLine, "icy-metaint:", 12) == 0) {
          metaint_ = atoi(gHdrLine + 12);
        }
      }
      hdrLineLen_ = 0;
    } else if (hdrLineLen_ + 1 < sizeof(gHdrLine)) {
      gHdrLine[hdrLineLen_++] = c;
    }
  }
  return len;
}

void RadioStream::processBodyBytesLocked(const uint8_t *data, size_t len) {
  if (!gMp3Ring || dramRingCap_ == 0) return;
  size_t pos = 0;
  while (pos < len) {
    if (metaRemaining_ > 0) {
      size_t take = len - pos;
      if (take > (size_t)metaRemaining_) take = (size_t)metaRemaining_;
      for (size_t i = 0; i < take; ++i) {
        if (metaPos_ < (int)sizeof(gMetaRaw) - 1) {
          gMetaRaw[metaPos_++] = (char)data[pos + i];
        }
      }
      pos += take;
      metaRemaining_ -= (int)take;
      if (metaRemaining_ == 0) {
        gMetaRaw[metaPos_] = '\0';
        if (metaTotal_ > 0 && metaPos_ > 0) {
          memcpy(gMetaPending, gMetaRaw, (size_t)metaPos_ + 1);
          metaPendingLen_ = (size_t)metaPos_;
          metaReady_ = true;
        }
        bytesUntilMeta_ = metaint_;
      }
      continue;
    }

    if (metaint_ > 0 && bytesUntilMeta_ == 0) {
      uint8_t lenByte = data[pos++];
      metaTotal_ = (int)lenByte * 16;
      metaRemaining_ = metaTotal_;
      metaPos_ = 0;
      if (metaRemaining_ == 0) {
        bytesUntilMeta_ = metaint_;
      }
      continue;
    }

    size_t audioChunk = len - pos;
    if (metaint_ > 0 && audioChunk > (size_t)bytesUntilMeta_) {
      audioChunk = (size_t)bytesUntilMeta_;
    }

    // Podczas opróżniania burst-on-connect zostawiaj zawsze >= 16 KB wolnego miejsca,
    // aby okno TCP pozostało szeroko otwarte (14 360 B) aż do całkowitego wyczyszczenia pre-rollu serwera!
    if (!prebufDone_) {
      size_t cap = totalMp3Capacity();
      size_t keepMax = (cap > 16384) ? (cap - 16384) : ((cap * 3) / 4);
      size_t curTot = totalMp3Buffered();
      if (curTot + audioChunk > keepMax) {
        size_t excess = (curTot + audioChunk) - keepMax;
        if (excess < 4096) excess = 4096;
        dropOldestMp3Locked(excess);
        burstDrainedTotal_ = burstDrainedTotal_ + (uint32_t)excess;
      }
    }

    pumpDramToIram();
    size_t space = dramRingCap_ - mp3Count_;
    size_t toWrite = (audioChunk < space) ? audioChunk : space;
    if (toWrite > 0) {
      size_t h = mp3Head_;
      size_t first = dramRingCap_ - h;
      if (first > toWrite) first = toWrite;
      memcpy(gMp3Ring + h, data + pos, first);
      size_t second = toWrite - first;
      if (second > 0) {
        memcpy(gMp3Ring, data + pos + first, second);
      }
      mp3Head_ = (h + toWrite) % dramRingCap_;
      mp3Count_ = mp3Count_ + toWrite;
      burstBytes250_ = burstBytes250_ + (uint32_t)toWrite;
      pos += toWrite;
      if (metaint_ > 0) bytesUntilMeta_ -= (int)toWrite;
      pumpDramToIram();
    } else {
      pos += audioChunk;
      if (metaint_ > 0) bytesUntilMeta_ -= (int)audioChunk;
    }
  }
}

int8_t RadioStream::onTcpRecv(struct tcp_pcb *tpcb, struct pbuf *p, int8_t err) {
  if (!p) {
    eofReached_ = true;
    sockClosed_ = true;
    return ERR_OK;
  }
  if (tpcb != pcb_ || err != ERR_OK) {
    pbuf_free(p);
    sockClosed_ = true;
    return ERR_OK;
  }

  uint32_t now = idfMillis();
  if (rxPhase_ == RxPhase::Body && lastDataMs_ != 0 && !netPausedFull_) {
    uint32_t g = now - lastDataMs_;
    if (g > maxNetGapMs_) maxNetGapMs_ = g;
  }
  lastDataMs_ = now;

  for (struct pbuf *q = p; q != nullptr; q = q->next) {
    if (!q->payload || q->len == 0) continue;
    const uint8_t *bytes = (const uint8_t *)q->payload;
    size_t qlen = q->len;
    size_t off = 0;
    if (rxPhase_ == RxPhase::Headers) {
      off = processHeaderBytesLocked(bytes, qlen);
    }
    if (rxPhase_ == RxPhase::Body && off < qlen) {
      processBodyBytesLocked(bytes + off, qlen - off);
    }
  }

  pbuf_free(p);

  size_t freeB = gMp3Ring ? (totalMp3Capacity() - totalMp3Buffered()) : STREAM_TCP_WND;
  if (freeB < 2048) {
    netPausedFull_ = true;
  }
  if (rxPhase_ == RxPhase::Headers || rxPhase_ == RxPhase::Body) {
    updateTcpWindowLocked();
  }
  return ERR_OK;
}

bool RadioStream::connectHttp(const std::string &url, int depth) {
  if (depth > 4) {
    lastError_ = "Za duzo przekierowan HTTP";
    return false;
  }

  std::string host, path;
  uint16_t port = 80;
  if (!parseHttpUrl(url, host, port, path)) {
    lastError_ = "Wymagany adres http://";
    return false;
  }

  closeSocket();
  printf("[STREAM] Laczenie: http://%s:%u%s (freeHeap=%lu)\n", host.c_str(),
         port, path.c_str(), (unsigned long)idfFreeDram());

  uint32_t ipNet = 0;
  if (!wifiLeanResolveHost(host.c_str(), &ipNet)) {
    lastError_ = "Blad DNS serwera stacji";
    return false;
  }

  if (!allocDecoder()) {
    lastError_ = "Brak pamieci RAM dla dekodera MP3";
    return false;
  }

  gHttpOutReqLen = snprintf(
      gHttpOutReq, sizeof(gHttpOutReq),
      "GET %s HTTP/1.0\r\n"
      "Host: %s\r\n"
      "User-Agent: ESP32-WebRadio/2.0-IDF\r\n"
      "Icy-MetaData: 1\r\n"
      "Accept: audio/mpeg, */*\r\n"
      "Connection: close\r\n\r\n",
      path.c_str(), host.c_str());

  ip_addr_t ipAddr = {};
  ip4_addr_set_u32(ip_2_ip4(&ipAddr), ipNet);

  LOCK_TCPIP_CORE();
  metaint_ = 0;
  bytesUntilMeta_ = 0;
  metaRemaining_ = 0;
  metaTotal_ = 0;
  metaPos_ = 0;
  metaReady_ = false;
  metaPendingLen_ = 0;
  inLen_ = 0;
  mp3Head_ = 0;
  mp3Tail_ = 0;
  mp3Count_ = 0;
  iramMp3Head_ = 0;
  iramMp3Tail_ = 0;
  iramMp3Words_ = 0;
  gotStatusLine_ = false;
  httpStatus_ = 0;
  hdrLineLen_ = 0;
  gStatusLine[0] = '\0';
  gRedirectUrl[0] = '\0';
  eofReached_ = false;
  sockClosed_ = false;
  netPausedFull_ = false;
  prebufDone_ = false;
  burstBytes250_ = 0;
  burstDrainedTotal_ = 0;
  rxPhase_ = RxPhase::Connecting;
  lastDataMs_ = idfMillis();

  pcb_ = tcp_new_ip_type(IPADDR_TYPE_V4);
  if (!pcb_) {
    sockClosed_ = true;
    rxPhase_ = RxPhase::Failed;
    UNLOCK_TCPIP_CORE();
    lastError_ = "Blad alokacji lwIP tcp_pcb";
    return false;
  }
  tcp_nagle_disable(pcb_);
  tcp_arg(pcb_, this);
  tcp_recv(pcb_, [](void *arg, struct tcp_pcb *tpcb, struct pbuf *p,
                    err_t err) -> err_t {
    return (err_t)RadioStream::onTcpRecvStatic(arg, tpcb, p, (int8_t)err);
  });
  tcp_err(pcb_, [](void *arg, err_t err) {
    RadioStream::onTcpErrStatic(arg, (int8_t)err);
  });

  err_t cerr = tcp_connect(
      pcb_, &ipAddr, port,
      [](void *arg, struct tcp_pcb *tpcb, err_t err) -> err_t {
        return (err_t)RadioStream::onTcpConnectedStatic(arg, tpcb, (int8_t)err);
      });
  if (cerr != ERR_OK) {
    tcp_arg(pcb_, nullptr);
    tcp_recv(pcb_, nullptr);
    tcp_err(pcb_, nullptr);
    tcp_abort(pcb_);
    pcb_ = nullptr;
    sockClosed_ = true;
    rxPhase_ = RxPhase::Failed;
    UNLOCK_TCPIP_CORE();
    lastError_ = "Nie mozna zainicjowac polaczenia TCP";
    return false;
  }
  UNLOCK_TCPIP_CORE();

  uint32_t t0 = idfMillis();
  while (idfMillis() - t0 < 5000) {
    RxPhase ph = rxPhase_;
    if (ph == RxPhase::Body || ph == RxPhase::Redirect || ph == RxPhase::Failed) {
      break;
    }
    if (sockClosed_) break;
    idfDelayMs(4);
  }

  if (gotStatusLine_) {
    printf("[STREAM] Status: %s\n", gStatusLine);
  }

  RxPhase finalPh = rxPhase_;
  if (finalPh == RxPhase::Redirect && gRedirectUrl[0] != '\0') {
    std::string loc(gRedirectUrl);
    closeSocket();
    if (strStartsWith(loc, "https://")) {
      loc = "http://" + loc.substr(8);
    } else if (!loc.empty() && loc[0] == '/') {
      char pbuf[16];
      snprintf(pbuf, sizeof(pbuf), "%u", (unsigned)port);
      loc = "http://" + host + ":" + pbuf + loc;
    }
    printf("[STREAM] Przekierowanie (%d) -> %s\n", httpStatus_, loc.c_str());
    return connectHttp(loc, depth + 1);
  }

  if (finalPh != RxPhase::Body) {
    closeSocket();
    if (httpStatus_ > 0) {
      char eb[48];
      snprintf(eb, sizeof(eb), "Blad HTTP %d", httpStatus_);
      lastError_ = eb;
    } else {
      lastError_ = "Brak odpowiedzi serwera stacji";
    }
    return false;
  }

  lastSrcRate_ = 0;
  sampleRate_ = 0;
  bitrateKbps_ = 0;
  decodedFrames_ = 0;
  lastRingWriteMs_ = idfMillis();
  bufStartMs_ = idfMillis();
  burstCheckMs_ = idfMillis();
  lastWndRetryMs_ = idfMillis();
  maxNetGapMs_ = 0;
  maxDecMs_ = 0;
  printf("[STREAM] Polaczono OK (metaint=%d, freeHeap=%lu, maxblk=%lu)\n",
         metaint_, (unsigned long)idfFreeDram(),
         (unsigned long)idfMaxDramBlock());
  return true;
}

void RadioStream::parseIcyMeta(const char *meta, size_t len) {
  std::string s(meta, len);
  size_t idx = s.find("StreamTitle='");
  if (idx == std::string::npos) return;
  size_t start = idx + 13;
  size_t end = s.find("';", start);
  if (end == std::string::npos) end = s.find('\'', start);
  if (end == std::string::npos || end <= start) return;

  std::string title = s.substr(start, end - start);
  strTrimInPlace(title);
  if (!title.empty() && title != nowPlaying_) {
    nowPlaying_ = title;
    printf("[ICY] Teraz gra: %s\n", title.c_str());
  }
}

void RadioStream::pumpDramToIram() {
  if (!gMp3Ring || dramRingCap_ == 0 || !gIramMp3Buf || iramMp3CapWords_ == 0) {
    return;
  }

  volatile uint32_t *iramDst = (volatile uint32_t *)gIramMp3Buf;
  size_t t = mp3Tail_;
  size_t ih = iramMp3Head_;
  size_t mc = mp3Count_;
  size_t iw = iramMp3Words_;
  const size_t icap = iramMp3CapWords_;
  const size_t dcap = dramRingCap_;

  while (mc >= 4 && iw < icap) {
    uint32_t b0 = gMp3Ring[t];
    if (++t == dcap) t = 0;
    uint32_t b1 = gMp3Ring[t];
    if (++t == dcap) t = 0;
    uint32_t b2 = gMp3Ring[t];
    if (++t == dcap) t = 0;
    uint32_t b3 = gMp3Ring[t];
    if (++t == dcap) t = 0;
    mc -= 4;

    iramDst[ih] = b0 | (b1 << 8) | (b2 << 16) | (b3 << 24);
    if (++ih == icap) ih = 0;
    iw++;
  }
  mp3Tail_ = t;
  mp3Count_ = mc;
  iramMp3Head_ = ih;
  iramMp3Words_ = iw;
}

void RadioStream::fillAudioBuffer() {
  if (!gMp3InBuf || !gMp3Ring) return;

  if (metaReady_) {
    char localMeta[192];
    size_t localLen = 0;
    LOCK_TCPIP_CORE();
    if (metaReady_) {
      localLen = metaPendingLen_;
      if (localLen >= sizeof(localMeta)) localLen = sizeof(localMeta) - 1;
      memcpy(localMeta, gMetaPending, localLen);
      localMeta[localLen] = '\0';
      metaReady_ = false;
    }
    UNLOCK_TCPIP_CORE();
    if (localLen > 0) {
      parseIcyMeta(localMeta, localLen);
    }
  }

  if (!prebufDone_) return;

  if (inLen_ + 4 > MP3_IN_BUF_SIZE) {
    uint32_t now = idfMillis();
    if (!sockClosed_ && !netPausedFull_ && (now - lastDataMs_ >= 200) &&
        (now - lastWndRetryMs_ >= 160)) {
      LOCK_TCPIP_CORE();
      if (pcb_ && !sockClosed_ && pcb_->rcv_wnd >= 4308) {
        tcp_update_rcv_ann_wnd(pcb_);
        tcp_set_flags(pcb_, TF_ACK_NOW);
        tcp_output(pcb_);
        lastWndRetryMs_ = now;
      }
      UNLOCK_TCPIP_CORE();
    }
    return;
  }

  LOCK_TCPIP_CORE();
  pumpDramToIram();
  if (gIramMp3Buf && iramMp3CapWords_ > 0) {
    const volatile uint32_t *iramSrc = (const volatile uint32_t *)gIramMp3Buf;
    size_t it = iramMp3Tail_;
    size_t iw = iramMp3Words_;
    const size_t icap = iramMp3CapWords_;
    while (iw > 0 && inLen_ + 4 <= MP3_IN_BUF_SIZE) {
      uint32_t w = iramSrc[it];
      if (++it == icap) it = 0;
      iw--;
      gMp3InBuf[inLen_ + 0] = (uint8_t)(w & 0xFFU);
      gMp3InBuf[inLen_ + 1] = (uint8_t)((w >> 8) & 0xFFU);
      gMp3InBuf[inLen_ + 2] = (uint8_t)((w >> 16) & 0xFFU);
      gMp3InBuf[inLen_ + 3] = (uint8_t)((w >> 24) & 0xFFU);
      inLen_ += 4;
    }
    iramMp3Tail_ = it;
    iramMp3Words_ = iw;
    pumpDramToIram();
  } else if (dramRingCap_ > 0 && mp3Count_ > 0 && inLen_ < MP3_IN_BUF_SIZE) {
    size_t need = MP3_IN_BUF_SIZE - inLen_;
    size_t mc = mp3Count_;
    size_t mt = mp3Tail_;
    size_t take = (need < mc) ? need : mc;
    size_t first = dramRingCap_ - mt;
    if (first > take) first = take;
    memcpy(gMp3InBuf + inLen_, gMp3Ring + mt, first);
    size_t second = take - first;
    if (second > 0) {
      memcpy(gMp3InBuf + inLen_ + first, gMp3Ring, second);
    }
    mp3Tail_ = (mt + take) % dramRingCap_;
    mp3Count_ = mc - take;
    inLen_ += take;
  }

  size_t freeB = totalMp3Capacity() - totalMp3Buffered();
  if (freeB < 2048) {
    netPausedFull_ = true;
    lastDataMs_ = idfMillis();
  } else if (freeB >= 8616) {
    if (netPausedFull_) {
      netPausedFull_ = false;
      lastDataMs_ = idfMillis();
    }
  }
  updateTcpWindowLocked();
  uint32_t nowAck = idfMillis();
  if (pcb_ && !sockClosed_ && !netPausedFull_ && pcb_->rcv_wnd >= 4308 &&
      (nowAck - lastDataMs_ >= 200) && (nowAck - lastWndRetryMs_ >= 160)) {
    tcp_update_rcv_ann_wnd(pcb_);
    tcp_set_flags(pcb_, TF_ACK_NOW);
    tcp_output(pcb_);
    lastWndRetryMs_ = nowAck;
  }
  UNLOCK_TCPIP_CORE();
}

void RadioStream::pushStereo44k(const int16_t *stereoSamples, size_t frames) {
  if (!ring_ || frames == 0) return;
  ring_->write((const uint8_t *)stereoSamples, frames * 4);
  lastRingWriteMs_ = idfMillis();
}

void RadioStream::handlePcmFrame(int samprate, int channels, int bitrateKbps,
                                 const int16_t *pcm, size_t inFrames) {
  if (samprate <= 0 || channels <= 0 || inFrames == 0) return;

  if (sampleRate_ == 0) {
    printf(
        "[STREAM] Pierwsza ramka MP3: %d Hz, %d ch, %d kbps, freeHeap=%lu, maxblk=%lu\n",
        samprate, channels, bitrateKbps, (unsigned long)idfFreeDram(),
        (unsigned long)idfMaxDramBlock());
  }
  sampleRate_ = samprate;
  bitrateKbps_ = bitrateKbps;
  state_ = StreamState::Playing;

  if (samprate == 44100 && channels == 2) {
    pushStereo44k(pcm, inFrames);
    return;
  }

  if (samprate == 44100 && channels == 1) {
    size_t idx = 0;
    while (idx < inFrames) {
      size_t n = std::min((size_t)64, inFrames - idx);
      for (size_t i = 0; i < n; ++i) {
        int16_t s = pcm[idx + i];
        gResampleChunk[i * 2] = s;
        gResampleChunk[i * 2 + 1] = s;
      }
      pushStereo44k(gResampleChunk, n);
      idx += n;
    }
    return;
  }

  if (lastSrcRate_ != samprate) {
    lastSrcRate_ = samprate;
    resamplePosQ16_ = 0;
    prevL_ = 0;
    prevR_ = 0;
  }

  const uint32_t stepQ16 =
      (uint32_t)(((uint64_t)(uint32_t)samprate << 16) / 44100ULL);
  const uint32_t limitQ16 = (uint32_t)inFrames << 16;
  size_t outCount = 0;

  while (resamplePosQ16_ < limitQ16) {
    uint32_t idx = resamplePosQ16_ >> 16;
    int32_t fracQ15 = (int32_t)((resamplePosQ16_ >> 1) & 0x7FFFU);

    int32_t l0, r0, l1, r1;
    if (idx == 0) {
      l0 = prevL_;
      r0 = prevR_;
    } else {
      l0 = (channels == 2) ? pcm[(idx - 1) * 2] : pcm[idx - 1];
      r0 = (channels == 2) ? pcm[(idx - 1) * 2 + 1] : pcm[idx - 1];
    }
    l1 = (channels == 2) ? pcm[idx * 2] : pcm[idx];
    r1 = (channels == 2) ? pcm[idx * 2 + 1] : pcm[idx];

    gResampleChunk[outCount * 2] = (int16_t)(l0 + (((l1 - l0) * fracQ15) >> 15));
    gResampleChunk[outCount * 2 + 1] =
        (int16_t)(r0 + (((r1 - r0) * fracQ15) >> 15));
    outCount++;
    if (outCount == 64) {
      pushStereo44k(gResampleChunk, outCount);
      outCount = 0;
    }
    resamplePosQ16_ += stepQ16;
  }
  if (outCount > 0) pushStereo44k(gResampleChunk, outCount);

  resamplePosQ16_ -= limitQ16;
  prevL_ = (channels == 2) ? pcm[(inFrames - 1) * 2] : pcm[inFrames - 1];
  prevR_ = (channels == 2) ? pcm[(inFrames - 1) * 2 + 1] : pcm[inFrames - 1];
}

void RadioStream::loop() {
  if (!wantPlay_) {
    closeSocket();
    if (state_ != StreamState::Stopped) state_ = StreamState::Stopped;
    return;
  }

  if (!wifiLeanIsConnected()) {
    closeSocket();
    state_ = StreamState::Error;
    lastError_ = "Brak polaczenia Wi-Fi";
    return;
  }

  bool needReconnect =
      reconnectFlag_ || (sockClosed_ && totalMp3Buffered() == 0 && inLen_ < 128);
  if (needReconnect) {
    uint32_t now = idfMillis();
    if (!reconnectFlag_ && now < nextRetryMs_) return;

    if (eofReached_ && !reconnectFlag_) {
      printf("[STREAM] Serwer zamknal strumien TCP (EOF), wznawiam...\n");
    }
    reconnectFlag_ = false;
    state_ = StreamState::Connecting;
    closeSocket();
    if (ring_) ring_->clear();

    if (!connectHttp(targetUrl_)) {
      state_ = StreamState::Error;
      closeSocket();
      freeDecoder();
      nextRetryMs_ = idfMillis() + 3000;
      return;
    }
    state_ = StreamState::Buffering;
    return;
  }

  fillAudioBuffer();

  uint32_t now = idfMillis();
  if (!netPausedFull_ && !sockClosed_ && lastDataMs_ != 0) {
    uint32_t idleMs = now - lastDataMs_;
    if (idleMs > maxNetGapMs_) maxNetGapMs_ = idleMs;
    if (idleMs > 12000) {
      printf("[STREAM] Timeout danych (12 s), ponawiam polaczenie...\n");
      closeSocket();
      nextRetryMs_ = idfMillis() + 1000;
      return;
    }
  }

  if (state_ == StreamState::Buffering && !prebufDone_) {
    uint32_t elapsed = now - bufStartMs_;
    if (now - burstCheckMs_ < 250 && elapsed < 4200) {
      return;
    }
    LOCK_TCPIP_CORE();
    uint32_t chunk250 = burstBytes250_;
    burstBytes250_ = 0;
    size_t bufferedNow = totalMp3Buffered();
    uint32_t drained = burstDrainedTotal_;
    burstCheckMs_ = now;

    bool stillBursting = (chunk250 > 11000U) && (elapsed < 4200);
    bool haveEnough = (bufferedNow >= MP3_PREBUF_BYTES) || (elapsed >= 2000);
    if (stillBursting || !haveEnough) {
      updateTcpWindowLocked();
      UNLOCK_TCPIP_CORE();
      return;
    }
    prebufDone_ = true;
    maxNetGapMs_ = 0;
    lastDataMs_ = now;
    updateTcpWindowLocked();
    UNLOCK_TCPIP_CORE();

    printf(
        "[STREAM] Pre-buffer gotowy po %lu ms: %u B w buforze (oprozniono burst: %lu KB)\n",
        (unsigned long)elapsed, (unsigned)bufferedNow,
        (unsigned long)(drained / 1024));
    if (ring_) ring_->clear();
    lastRingWriteMs_ = now;
  }

  size_t minFree = 4608;
  if (sampleRate_ > 0 && sampleRate_ < 44100) {
    uint32_t baseBytes = (sampleRate_ < 32000) ? 2304UL : 4608UL;
    minFree = (size_t)((baseBytes * 44100UL) / (uint32_t)sampleRate_) + 256;
    if (ring_ && ring_->capacity() > 2048 &&
        minFree > ring_->capacity() - 2048) {
      minFree = ring_->capacity() - 2048;
    }
  }

  if (ring_ && ring_->freeSpace() < minFree) {
    if (idfMillis() - lastRingWriteMs_ > 1500) {
      ring_->clear();
      lastRingWriteMs_ = idfMillis();
    } else {
      return;
    }
  }

  if (!gMp3Dec || !gMp3InBuf || !gPcmOut) return;

  int maxFrames = (ring_ && ring_->fillPercent() < 55) ? 2 : 1;
  for (int f = 0; f < maxFrames; ++f) {
    if (ring_ && ring_->freeSpace() < minFree) break;
    if (inLen_ < 1088) {
      fillAudioBuffer();
      if (inLen_ < 1088 && !sockClosed_) break;
      if (inLen_ < 8) break;
    }

    mp3dec_frame_info_t info = {};
    uint32_t tDec = idfMillis();
    int samples =
        mp3dec_decode_frame(gMp3Dec, gMp3InBuf, (int)inLen_, gPcmOut, &info);
    uint32_t decMs = idfMillis() - tDec;
    if (decMs > maxDecMs_) maxDecMs_ = decMs;

    if (info.frame_bytes > 0) {
      size_t consumed = (size_t)info.frame_bytes;
      if (consumed >= inLen_) {
        inLen_ = 0;
      } else {
        memmove(gMp3InBuf, gMp3InBuf + consumed, inLen_ - consumed);
        inLen_ -= consumed;
      }
    } else if (inLen_ >= MP3_IN_BUF_SIZE - 128) {
      memmove(gMp3InBuf, gMp3InBuf + 256, inLen_ - 256);
      inLen_ -= 256;
    } else {
      break;
    }

    if (samples > 0) {
      decodedFrames_++;
      if (!g_minimp3_granule_cb) {
        handlePcmFrame(info.hz, info.channels, info.bitrate_kbps, gPcmOut,
                       (size_t)samples);
      }
    }
  }
}
