#pragma once

#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/portmacro.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Bufor kołowy PCM 44.1 kHz 16-bit stereo (1 ramka = 4 bajty = 1x uint32_t).
// Przechowywany w czystym 32-bitowym IRAM SRAM0 (< 0x400A0000) z dostępem
// wyłącznie przez 32-bitowe odczyty/zapisy (l32i/s32i) — 0 B kosztu 8-bitowego DRAM!
class AudioRingBuffer {
 public:
  AudioRingBuffer() = default;
  ~AudioRingBuffer() { end(); }

  static bool isPureSram0(const void *p) {
    uintptr_t a = (uintptr_t)p;
    return a >= 0x40080000UL && a < 0x400A0000UL;
  }

  bool begin(size_t capacityBytes) {
    end();
    size_t frames = capacityBytes / 4;
    if (frames < 1024) frames = 1024;

    inIram_ = true;
    size_t tryFrames = frames;
    while (tryFrames >= 2048) {
      uint32_t *cand = (uint32_t *)heap_caps_malloc(
          tryFrames * sizeof(uint32_t), MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
      if (cand && isPureSram0(cand)) {
        buf_ = cand;
        frames = tryFrames;
        break;
      }
      if (cand) heap_caps_free(cand);
      tryFrames -= 256;
    }
    if (!buf_) {
      frames = 2048;
      buf_ = (uint32_t *)heap_caps_malloc(frames * sizeof(uint32_t),
                                          MALLOC_CAP_EXEC | MALLOC_CAP_32BIT);
    }
    if (!buf_) {
      inIram_ = false;
      frames = 1536;
      buf_ = (uint32_t *)heap_caps_malloc(frames * sizeof(uint32_t),
                                          MALLOC_CAP_8BIT);
    }
    if (!buf_) return false;

    capFrames_ = frames;
    head_ = 0;
    tail_ = 0;
    count_ = 0;
    printf("[BUF] AudioRingBuffer %u B @ %p (%s)\n",
           (unsigned)(frames * 4), (void *)buf_,
           isPureSram0(buf_) ? "czysty IRAM SRAM0"
                             : (inIram_ ? "D/IRAM" : "DRAM"));
    return true;
  }

  void end() {
    if (buf_) {
      heap_caps_free(buf_);
      buf_ = nullptr;
    }
    capFrames_ = head_ = tail_ = count_ = 0;
  }

  void clear() {
    portENTER_CRITICAL(&mux_);
    head_ = 0;
    tail_ = 0;
    count_ = 0;
    underruns_ = 0;
    overflows_ = 0;
    portEXIT_CRITICAL(&mux_);
  }

  uint32_t getUnderruns() const { return underruns_; }
  uint32_t getOverflows() const { return overflows_; }

  size_t available() const {
    portENTER_CRITICAL(&mux_);
    size_t c = count_ * 4;
    portEXIT_CRITICAL(&mux_);
    return c;
  }

  size_t freeSpace() const {
    portENTER_CRITICAL(&mux_);
    size_t f = (capFrames_ - count_) * 4;
    portEXIT_CRITICAL(&mux_);
    return f;
  }

  size_t capacity() const { return capFrames_ * 4; }

  uint8_t fillPercent() const {
    if (capFrames_ == 0) return 0;
    portENTER_CRITICAL(&mux_);
    uint8_t pct = (uint8_t)((count_ * 100UL) / capFrames_);
    portEXIT_CRITICAL(&mux_);
    return pct;
  }

  // Zapisuje pełne ramki stereo (wielokrotność 4 bajtów) wyłącznie przez s32i
  size_t write(const uint8_t *data, size_t len) {
    if (!buf_ || len < 4) return 0;
    size_t inFrames = len / 4;
    const uint32_t *src = (const uint32_t *)data;

    portENTER_CRITICAL(&mux_);
    size_t space = capFrames_ - count_;
    size_t toWrite = (inFrames < space) ? inFrames : space;
    if (toWrite < inFrames) overflows_ = overflows_ + (uint32_t)(inFrames - toWrite);
    volatile uint32_t *dst = (volatile uint32_t *)buf_;
    size_t h = head_;
    size_t cap = capFrames_;

    size_t first = cap - h;
    if (first > toWrite) first = toWrite;
    for (size_t i = 0; i < first; ++i) dst[h + i] = src[i];
    size_t second = toWrite - first;
    for (size_t i = 0; i < second; ++i) dst[i] = src[first + i];

    head_ = (h + toWrite) % cap;
    count_ += toWrite;
    portEXIT_CRITICAL(&mux_);

    return toWrite * 4;
  }

  // Odczytuje dane PCM przez l32i z zastosowaniem głośności (0..256 w Q8)
  size_t readWithVolume(uint8_t *out, size_t len, uint16_t gainQ8, bool muted) {
    if (!buf_ || len == 0) {
      if (out && len > 0) memset(out, 0, len);
      return 0;
    }

    size_t reqFrames = len / 4;
    uint32_t *dst32 = (uint32_t *)out;

    portENTER_CRITICAL(&mux_);
    size_t toRead = (reqFrames < count_) ? reqFrames : count_;
    const volatile uint32_t *src = (const volatile uint32_t *)buf_;
    size_t t = tail_;
    size_t cap = capFrames_;

    size_t first = cap - t;
    if (first > toRead) first = toRead;
    for (size_t i = 0; i < first; ++i) dst32[i] = src[t + i];
    size_t second = toRead - first;
    for (size_t i = 0; i < second; ++i) dst32[first + i] = src[i];

    tail_ = (t + toRead) % cap;
    count_ -= toRead;
    portEXIT_CRITICAL(&mux_);

    size_t readBytes = toRead * 4;
    if (readBytes < len) {
      underruns_ = underruns_ + 1;
      memset(out + readBytes, 0, len - readBytes);
    }

    if (muted || gainQ8 == 0) {
      memset(out, 0, readBytes);
    } else if (gainQ8 != 256 && readBytes > 0) {
      int16_t *samples = (int16_t *)out;
      size_t n = readBytes / 2;
      for (size_t i = 0; i < n; ++i) {
        int32_t v = ((int32_t)samples[i] * (int32_t)gainQ8) >> 8;
        if (v > 32767) v = 32767;
        if (v < -32768) v = -32768;
        samples[i] = (int16_t)v;
      }
    }
    return readBytes;
  }

 private:
  uint32_t *buf_ = nullptr;
  bool inIram_ = false;
  size_t capFrames_ = 0;
  size_t head_ = 0;
  size_t tail_ = 0;
  size_t count_ = 0;
  volatile uint32_t underruns_ = 0;
  volatile uint32_t overflows_ = 0;
  mutable portMUX_TYPE mux_ = portMUX_INITIALIZER_UNLOCKED;
};
