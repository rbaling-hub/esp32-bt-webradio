#pragma once

#include <stddef.h>

// Opcjonalne domyślne dane sieci Wi-Fi.
// Jeśli pozostawisz puste "", ESP32 uruchomi punkt dostępowy (AP)
// "ESP32-Radio" (hasło: "radio1234") i panel konfiguracji pod http://192.168.4.1
#define DEFAULT_WIFI_SSID ""
#define DEFAULT_WIFI_PASS ""

// Opcjonalna domyślna nazwa głośnika Bluetooth (można też wybrać przez skaner na stronie WWW)
#define DEFAULT_BT_SPEAKER ""

// Konfiguracja punktu dostępowego (tryb awaryjny / pierwsza konfiguracja)
#define AP_SSID "ESP32-Radio"
#define AP_PASS "radio1234"

// Nazwa hosta sieciowego
#define MDNS_HOSTNAME "esp32-radio"

// Nazwa urządzenia ESP32 widoczna w Bluetooth
#define BT_DEVICE_NAME "ESP32-WebRadio"

// Rozmiar bufora kołowego PCM w czystym 32-bitowym IRAM SRAM0 (44.1 kHz 16-bit stereo = 176 400 B/s)
// 12 KB PCM (~70 ms, >43 ms zapasu przed dekodowaniem); resztę wolnego SRAM0 przejmuje minimp3 + FIFO MP3!
#define AUDIO_RING_BUFFER_SIZE (12 * 1024)

// Maksymalna liczba zapisanych stacji w pamięci NVS
#define MAX_STATIONS 16

struct DefaultStation {
  const char *name;
  const char *url;
};

// Domyślne stacje radiowe (strumienie HTTP MP3)
static const DefaultStation DEFAULT_STATIONS[] = {
    {"RMF FM", "http://rs6-krk2.rmfstream.pl/rmf_fm"},
    {"RMF Classic", "http://rs6-krk2.rmfstream.pl/rmf_classic"},
    {"RMF MAXX", "http://rs6-krk2.rmfstream.pl/rmf_maxxx"},
    {"Radio ZET", "http://zt02.cdn.eurozet.pl/zet-net.mp3"},
    {"Antyradio", "http://an02.cdn.eurozet.pl/ant-waw.mp3"},
    {"Meloradio", "http://ml02.cdn.eurozet.pl/mel-waw.mp3"},
    {"Radio Nowy Swiat", "http://stream.rcs.revma.com/ypqt40u0x1zuv"},
    {"SomaFM Groove Salad", "http://ice1.somafm.com/groovesalad-128-mp3"},
};

static const size_t DEFAULT_STATIONS_COUNT =
    sizeof(DEFAULT_STATIONS) / sizeof(DEFAULT_STATIONS[0]);
