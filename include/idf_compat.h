#pragma once

#include <ctype.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <algorithm>
#include <string>

static inline uint32_t idfMillis() {
  return (uint32_t)(esp_timer_get_time() / 1000ULL);
}

static inline void idfDelayMs(uint32_t ms) {
  if (ms == 0) {
    taskYIELD();
    return;
  }
  TickType_t ticks = (TickType_t)((ms + portTICK_PERIOD_MS - 1) / portTICK_PERIOD_MS);
  if (ticks == 0) ticks = 1;
  vTaskDelay(ticks);
}

static inline uint32_t idfFreeDram() {
  return (uint32_t)heap_caps_get_free_size(MALLOC_CAP_8BIT);
}

static inline uint32_t idfMaxDramBlock() {
  return (uint32_t)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT);
}

static inline void strTrimInPlace(std::string &s) {
  size_t b = 0;
  while (b < s.size() && isspace((unsigned char)s[b])) ++b;
  size_t e = s.size();
  while (e > b && isspace((unsigned char)s[e - 1])) --e;
  if (b == 0 && e == s.size()) return;
  s = s.substr(b, e - b);
}

static inline bool strStartsWith(const std::string &s, const char *prefix) {
  size_t plen = strlen(prefix);
  return s.size() >= plen && memcmp(s.data(), prefix, plen) == 0;
}

static inline bool strEqualsIgnoreCase(const std::string &a,
                                       const std::string &b) {
  return a.size() == b.size() && strncasecmp(a.c_str(), b.c_str(), a.size()) == 0;
}
