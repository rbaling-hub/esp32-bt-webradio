#include <driver/gpio.h>
#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdio.h>

#include "audio_buffer.h"
#include "bt_audio.h"
#include "idf_compat.h"
#include "radio_config.h"
#include "radio_storage.h"
#include "radio_stream.h"
#include "web_ui.h"
#include "wifi_lean.h"

static constexpr gpio_num_t kLedPin = GPIO_NUM_2;

static RadioStorage gStorage;
static AudioRingBuffer gRing;
static BtAudioSource gBt;
static RadioStream gStream;
static RadioWebUI gWeb;

static bool gApMode = false;
static bool gAutoPlayPending = false;
static uint32_t gLastLedMs = 0;
static uint32_t gLastStatMs = 0;
static bool gLedState = false;

static bool connectWifiSta(const std::string &ssid, const std::string &pass) {
  if (ssid.empty()) return false;
  return wifiLeanStartSta(ssid.c_str(), pass.c_str(), MDNS_HOSTNAME, 15000);
}

static void startFallbackAp() {
  gApMode = true;
  wifiLeanStartAp(AP_SSID, AP_PASS);
  printf("========================================\n");
  printf("[WIFI] Uruchomiono tryb konfiguracji AP:\n");
  printf("       SSID  : %s\n", AP_SSID);
  printf("       Haslo : %s\n", AP_PASS);
  printf("       Panel : http://%s\n", wifiLeanGetIp().c_str());
  printf("========================================\n");
}

static void radioSetup() {
  gpio_reset_pin(kLedPin);
  gpio_set_direction(kLedPin, GPIO_MODE_OUTPUT);
  gpio_set_level(kLedPin, 0);

  idfDelayMs(300);
  printf("\n=== esp32-bt-webradio (Pure ESP-IDF %s | Classic BT A2DP + Web UI) ===\n",
         esp_get_idf_version());
  printf("[SYS] Wolny DRAM na starcie: %lu B (maxblk=%lu B, IRAM_32=%lu B)\n",
         (unsigned long)idfFreeDram(),
         (unsigned long)idfMaxDramBlock(),
         (unsigned long)heap_caps_get_free_size(MALLOC_CAP_32BIT));

  gStorage.begin();

  // 1. Najpierw alokuj bufory w czystym 32-bitowym IRAM SRAM0 (< 0x400A0000),
  //    zanim BT i Wi-Fi ruszą stertę:
  //    - AudioRingBuffer: 12 KB PCM (~68 ms)
  //    - RadioStream: 6 KB stanów minimp3 + do 48 KB FIFO MP3 (0 B DRAM!)
  if (!gRing.begin(AUDIO_RING_BUFFER_SIZE)) {
    printf("[SYS] Blad alokacji bufora audio!\n");
  }
  gStream.initIram();

  if (gBt.begin(&gRing, BT_DEVICE_NAME)) {
    gBt.setVolume(gStorage.getVolume());
    printf("[SYS] Wolny DRAM po inicjalizacji BT: %lu B (maxblk=%lu B)\n",
           (unsigned long)idfFreeDram(), (unsigned long)idfMaxDramBlock());
  } else {
    printf("[SYS] Ostrzezenie: Blad inicjalizacji Bluetooth A2DP!\n");
  }

  // 2. Połączenie z Wi-Fi STA lub uruchomienie punktu dostępowego (AP)
  if (connectWifiSta(gStorage.getWifiSsid(), gStorage.getWifiPass())) {
    gApMode = false;
    printf("[WEB] Panel WWW: http://%s\n", wifiLeanGetIp().c_str());
  } else {
    startFallbackAp();
  }

  printf("[SYS] Wolny DRAM po inicjalizacji Wi-Fi: %lu B (maxblk=%lu B)\n",
         (unsigned long)idfFreeDram(), (unsigned long)idfMaxDramBlock());

  // 3. Uruchom obsługę strumienia MP3 oraz serwer WWW
  if (!gApMode) {
    gStream.begin(&gRing);
  }
  gWeb.begin(&gStorage, &gBt, &gStream, &gRing, gApMode);

  // 4. Jeśli zapisano wcześniej głośnik Bluetooth, połącz automatycznie
  if (!gStorage.getBtMac().empty()) {
    gBt.connectByMac(gStorage.getBtMac(), gStorage.getBtName());
  } else if (!gStorage.getBtName().empty()) {
    gBt.connectByName(gStorage.getBtName());
  }

  // 5. Po włączeniu zasilania i nawiązaniu połączenia BT uruchom ostatnią stację
  gAutoPlayPending = !gApMode && !gStorage.getStations().empty();

  printf("[SYS] Gotowe! Wolny DRAM: %lu B (maxblk=%lu B)\n",
         (unsigned long)idfFreeDram(), (unsigned long)idfMaxDramBlock());
}

static void radioMainTask(void *arg) {
  (void)arg;
  radioSetup();

  while (true) {
    gWeb.loop();
    gBt.loop();

    if (gAutoPlayPending) {
      if (gStream.getState() != StreamState::Stopped) {
        gAutoPlayPending = false;
      } else if (gBt.getState() == BtState::Streaming) {
        gAutoPlayPending = false;
        const auto &stations = gStorage.getStations();
        if (!stations.empty()) {
          int idx = gStorage.getStationIndex();
          if (idx < 0 || idx >= (int)stations.size()) idx = 0;
          printf("[SYS] Auto-play po polaczeniu BT: [%d] %s (%s)\n", idx,
                 stations[idx].name.c_str(), stations[idx].url.c_str());
          gStream.play(stations[idx].url, stations[idx].name);
        }
      }
    }

    if (!gApMode) {
      gStream.loop();
    }

    uint32_t now = idfMillis();
    if (now - gLastStatMs >= 5000) {
      gLastStatMs = now;
      printf("[STAT] t=%lus heap=%lu maxblk=%lu bt=%d st=%d fr=%lu pcm=%u%% mp3=%u%% btKB=%lu ur=%lu ov=%lu btGap=%lums netGap=%lums dec=%lums\n",
             (unsigned long)(now / 1000),
             (unsigned long)idfFreeDram(),
             (unsigned long)idfMaxDramBlock(),
             (int)gBt.getState(), (int)gStream.getState(),
             (unsigned long)gStream.getDecodedFrames(),
             (unsigned)gRing.fillPercent(),
             (unsigned)gStream.getMp3BufferPercent(),
             (unsigned long)(gBt.getAudioBytesSent() / 1024),
             (unsigned long)gRing.getUnderruns(),
             (unsigned long)gRing.getOverflows(),
             (unsigned long)gBt.takeMaxBtGapMs(),
             (unsigned long)gStream.takeMaxNetGapMs(),
             (unsigned long)gStream.takeMaxDecMs());
    }

    if (gBt.isConnected() && gStream.isPlaying()) {
      gpio_set_level(kLedPin, 1);
    } else {
      uint32_t interval = gApMode ? 250 : 1000;
      if (now - gLastLedMs >= interval) {
        gLastLedMs = now;
        gLedState = !gLedState;
        gpio_set_level(kLedPin, gLedState ? 1 : 0);
      }
    }

    if (gStream.isPlaying() && (gRing.fillPercent() < 60 || gStream.getMp3BufferPercent() < 50)) {
      idfDelayMs(2);
    } else {
      idfDelayMs(4);
    }
  }
}

extern "C" void app_main(void) {
  setvbuf(stdout, nullptr, _IONBF, 0);
  xTaskCreatePinnedToCore(radioMainTask, "radio_main", 8192, nullptr, 1, nullptr, 1);
}
