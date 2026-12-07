# esp32-bt-webradio

Radio internetowe Bluetooth A2DP + panel WWW w czystym **ESP-IDF 6.1.1** (bez Arduino, bez PSRAM) dla modułu **ESP32-D0WD-V3** (4 MB Flash, 320 KB DRAM):
* **Transmisja dźwięku:** Bluetooth Classic **A2DP Source** (`BR/EDR only`, wyłączone BLE/SPP/HFP) bezpośrednio do głośnika lub słuchawek Bluetooth (`44,1 kHz` stereo 16-bit, szybki resampler stałoprzecinkowy `Q16` dla strumieni `48 kHz`, programowa regulacja głośności).
* **Dekoder i bufory zero-bloat:** lekki dekoder MP3 **`minimp3`** ([include/minimp3.h](include/minimp3.h)) ze stanami `6 KB`, buforem kołowym PCM **`12 KB`** i FIFO MP3 **`4 KB`** w czystym 32-bitowym **`SRAM0` IRAM** (`0 B` DRAM) + **`72 KB` bufora MP3 w DRAM** (**łącznie `76 KB` MP3** = `~3,25 s` przy `192 kbps` / `~4,9 s` przy `128 kbps`) przy **`~24–35 KB` wolnego DRAM** podczas grania.
* **Natywny stos sieciowy `lwIP`:** klient `tcp_pcb` z natywnym oknem **`TCP_WND = 14 360 B` (`10 × MSS`)**, silną histerezą RFC 813 (`8 616 B`), `SACK` i `12 pbuf OOSEQ`, obsługujący płynnie zarówno polskie stacje `192 kbps` (np. Polskie Radio Jedynka `48 kHz`), jak i stacje z USA (SomaFM).
* **Sterowanie przez WWW:** lekki nieblokujący serwer HTTP (`lwIP`, port 80) z polskim interfejsem serwowanym bezpośrednio z Flash DROM — wybór/dodawanie/usuwanie stacji, głośność, wyciszenie, skaner głośników Bluetooth, konfiguracja Wi-Fi (NVS) i podgląd RAM.

> **Artykuł techniczny:** przeczytaj historię optymalizacji i powody przejścia z `arduino-esp32` na czysty ESP-IDF w [docs/ARDUINO_TO_ESPIDF.md](docs/ARDUINO_TO_ESPIDF.md).

## Panel sterowania WWW

<p align="center">
  <img src="docs/images/webui-player.png" width="680" alt="Panel WWW esp32-bt-webradio — odtwarzacz i Bluetooth A2DP">
  <br>
  <em>Odtwarzacz, pasek bufora MP3, regulacja głośności oraz skaner głośników Bluetooth (A2DP)</em>
</p>

<p align="center">
  <img src="docs/images/webui-stations.png" width="680" alt="Panel WWW esp32-bt-webradio — stacje radiowe i diagnostyka">
  <br>
  <em>Lista stacji radiowych (NVS), konfiguracja Wi-Fi i diagnostyka wolnego RAM na żywo</em>
</p>

---

## Struktura projektu

* [platformio.ini](platformio.ini) — konfiguracja PlatformIO (`framework = espidf`, `esp32dev`, [partitions.csv](partitions.csv))
* [CMakeLists.txt](CMakeLists.txt) / [src/CMakeLists.txt](src/CMakeLists.txt) — konfiguracja budowania CMake dla ESP-IDF
* [sdkconfig.defaults](sdkconfig.defaults) — odchudzona konfiguracja ESP-IDF (`BR/EDR only`, bez SPIRAM/IPv6/BLE/WPA3, `TCP_WND=14360`, `SACK`, `COEX`)
* [partitions.csv](partitions.csv) — tablica partycji (`nvs` @ `0x9000`, `app0` @ `0x10000` `3 MB`)
* [include/idf_compat.h](include/idf_compat.h) — lekkie funkcje pomocnicze czasu, pamięci i napisów dla czystego ESP-IDF
* [include/radio_config.h](include/radio_config.h) — domyślne parametry AP (`ESP32-Radio`), rozmiar bufora PCM (`12 KB`) i domyślna lista stacji
* [include/audio_buffer.h](include/audio_buffer.h) — bezpieczny wielowątkowo bufor kołowy PCM w czystym 32-bitowym `SRAM0` IRAM (`12 KB`) z regulacją głośności
* [include/minimp3.h](include/minimp3.h) — dekoder MP3 dostosowany pod ESP32 (stany w 32-bitowym `SRAM0` IRAM)
* [src/bt_audio.h](src/bt_audio.h) / [src/bt_audio.cpp](src/bt_audio.cpp) — nadajnik Bluetooth Classic A2DP Source, skaner GAP, parowanie SSP/PIN, ton testowy 440 Hz
* [src/wifi_lean.h](src/wifi_lean.h) / [src/wifi_lean.cpp](src/wifi_lean.cpp) — lekka warstwa ESP-IDF `esp_wifi` / `esp_netif` (STA + fallback AP)
* [src/radio_stream.h](src/radio_stream.h) / [src/radio_stream.cpp](src/radio_stream.cpp) — natywny klient HTTP/ICY na `lwIP tcp_pcb`, `76 KB` bufora MP3 (DRAM + IRAM), histereza okna `8 616 B`, dekoder `minimp3` i resampler `Q16`
* [src/radio_storage.h](src/radio_storage.h) / [src/radio_storage.cpp](src/radio_storage.cpp) — natywny zapis ustawień Wi-Fi, głośnika BT, głośności i stacji w NVS (`webradio`)
* [src/web_ui.h](src/web_ui.h) / [src/web_ui.cpp](src/web_ui.cpp) — lekki, nieblokujący serwer HTTP na gniazdach `lwIP` (port 80) i JSON REST API
* [src/main.cpp](src/main.cpp) — punkt wejścia `app_main()`, zadanie `radio_main` na Core 1, telemetria `[STAT]` co 5 s i sygnalizacja LED
* [docs/ARDUINO_TO_ESPIDF.md](docs/ARDUINO_TO_ESPIDF.md) — artykuł techniczny: dlaczego przeszliśmy z `arduino-esp32` na czysty ESP-IDF
* [docs/images/esp32-module.jpg](docs/images/esp32-module.jpg) — zdjęcie docelowego modułu ESP32 DevKit (`ESP32-D0WD-V3`, `CP2102`, bez PSRAM)
* [docs/images/webui-player.png](docs/images/webui-player.png) / [docs/images/webui-stations.png](docs/images/webui-stations.png) — zrzuty ekranu panelu WWW

---

## Kompilacja i wgrywanie na ESP32

```powershell
# Kompilacja projektu (czysty ESP-IDF 6.1.1 przez PlatformIO)
python -m platformio run -e esp32dev

# Pierwsze wgranie (bootloader + partycje + firmware; zachowuje partycję NVS 0x9000)
python -m esptool --chip esp32 --port COM4 --baud 460800 --connect-attempts 30 --before no-reset --after hard-reset write-flash -z 0x1000 .pio\build\esp32dev\bootloader.bin 0x8000 .pio\build\esp32dev\partitions.bin 0x10000 .pio\build\esp32dev\firmware.bin

# Kolejne wgrania samego firmware
python -m esptool --chip esp32 --port COM4 --baud 460800 --connect-attempts 30 --before no-reset --after hard-reset write-flash -z 0x10000 .pio\build\esp32dev\firmware.bin
```
> **Wskazówka:** Jeśli wymagany jest ręczny tryb bootloadera: **przytrzymaj `BOOT` → kliknij krótko `EN` → puść `BOOT`**. Zmień `COM4` na port swojego konwertera USB-UART.

---

## Konfiguracja i obsługa

1. **Wi-Fi:** przy braku zapisanej sieci ESP32 uruchamia punkt dostępowy **`ESP32-Radio`** (hasło: **`radio1234`**) z panelem na **`http://192.168.4.1`**. Po zapisaniu sieci domowej panel jest dostępny pod adresem IP wypisanym w monitorze szeregowym (np. `http://192.168.1.50`).
2. **Bluetooth:** włącz głośnik w trybie parowania → kliknij **Skanuj głośniki BT** → kliknij **Połącz**. Głośnik zapisuje się w NVS — po każdym włączeniu zasilania ESP32 łączy się z nim automatycznie i od razu uruchamia ostatnio odtwarzaną stację.
3. **Dioda LED (`GPIO 2`):** szybkie miganie (`250 ms`) = tryb AP, wolne miganie (`1 s`) = gotowe Wi-Fi STA, ciągłe świecenie = połączony głośnik BT i aktywne odtwarzanie.

---

## Wymagania sprzętowe i zasoby

<p align="center">
  <img src="docs/images/esp32-module.jpg" width="320" alt="Moduł ESP32-D0WD-V3 DevKit (CP2102, brak PSRAM)">
  <br>
  <em>Docelowy moduł ESP32 DevKit (ESP32-D0WD-V3 rev v3.1, CP2102, 4 MB Flash, brak PSRAM)</em>
</p>

| Parametr | Wartość |
|---|---|
| **Układ (Chip)** | `ESP32` z obsługą **Bluetooth Classic** (testowane na `ESP32-D0WD-V3 rev v3.1`, Dual Core `240 MHz`, **bez PSRAM**) |
| **Flash / Partycje** | `4 MB`, [partitions.csv](partitions.csv) (`3 MB` app0; zajętość **`34,2%`** / `1 076 KB`) |
| **RAM statyczny / wolny DRAM** | Statyczny **`23,5%`** (`77 KB`); wolny DRAM po starcie **`117–123 KB`**, podczas grania (`76 KB` bufor MP3) **`24–35 KB`** |
| **Monitor szeregowy** | `115200` baud |

---

## Licencja

Kod projektu jest udostępniany na licencji **MIT** — szczegóły w pliku [LICENSE](LICENSE).  
Dekoder [include/minimp3.h](include/minimp3.h) bazuje na bibliotece `minimp3` (CC0 1.0 Public Domain).
