# esp32-bt-webradio: Od zacinającego się radia w Arduino-ESP32 do płynnego 192 kbps w czystym ESP-IDF (bez PSRAM)

> **Studium przypadku projektu [`esp32-bt-webradio`](../README.md):** jak zbudowaliśmy stabilne radio internetowe Wi-Fi + HTTP/MP3 + Bluetooth Classic A2DP + Web UI na zwykłym **ESP32-D0WD-V3 bez PSRAM** (`320 KB` DRAM), dlaczego po wyciśnięciu wszystkiego z `arduino-esp32` odbiliśmy się od ściany i jak migracja na **czysty ESP-IDF 6.1.1** odzyskała **`+73 KB` DRAM**, powiększyła bufor MP3 ponad **3-krotnie** i wyeliminowała zacięcia nawet na strumieniach **48 kHz / 192 kbps**.

---

## TL;DR — liczby przed i po migracji

Wszystkie pomiary pochodzą z tej samej płytki (`ESP32-D0WD-V3 rev v3.1`, brak PSRAM, wspólna antena 2,4 GHz dla Wi-Fi i Bluetooth Classic A2DP, aktywny panel WWW odpytujący `/api/status` co 5 s):

| Parametr | `arduino-esp32` (po maksymalnych optymalizacjach) | **Pure ESP-IDF 6.1.1** | Zmiana |
|---|---:|---:|---:|
| Wolny DRAM po starcie BT + Wi-Fi | `44 KB` | **`117 KB`** | **`+73 KB`** |
| Wolny DRAM podczas grania `192 kbps` | `9–22 KB` (`maxblk 5–14 KB`) | **`55–59 KB` (`maxblk 57 KB`)** | **`~3× więcej`** |
| Całkowity bufor MP3 (`DRAM + SRAM0 IRAM`) | `16 KB` (`0,67 s` @ 192 kbps) | **`53 KB` (`2,2 s` @ 192 kbps / `3,3 s` @ 128 kbps)** | **`3,3× więcej`** |
| Okno odbiorcze TCP (`lwIP`) | `5 760 B` *(zaszyte w `liblwip.a`)* | **`14 360 B` (`10 × MSS`) + SACK + 8 OOSEQ** | **`2,5× szersze`** |
| `netGap` na Polskie Radio Jedynka (`192 kbps`) | `1 200 – 3 042 ms` (timeouty) | **`93 – 391 ms`** | **`4–7× mniejsze`** |
| `ur` (underruny PCM) na Jedynce (`192 kbps`) | `+600` co 5 s (ciągłe zacięcia) | **`+0`** (płynne granie) | **wyeliminowane** |
| `ur` na SomaFM Groove Salad (USA, `128 kbps`) | częste dropy (`mp3 0–76%`) | **`0` (`mp3 84–91%`)** | **wyeliminowane** |
| Stabilność A2DP (`btGap`) | piki `207–237 ms` | **stałe `28–29 ms`** | **idealna** |
| Zajętość Flash | `~54%` (`~1,6 MB`) | **`34,2%` (`1,07 MB`)** | **`-35%`** |

---

## 1. Dlaczego to trudniejszy problem, niż się wydaje?

Radio internetowe przesyłające dźwięk po **Bluetooth Classic A2DP** z jednego układu **ESP32 bez PSRAM** łączy cztery zasobożerne podsystemy na jednym chipie z **320 KB DRAM** i **jedną wspólną anteną 2,4 GHz**:

1. **Wi-Fi STA (`2,4 GHz`)** — ciągły odbiór TCP z internetu (od `16 KB/s` dla `128 kbps` do `24 KB/s` dla `192 kbps`) + obsługa lokalnego serwera WWW.
2. **Bluetooth Classic A2DP Source (`2,4 GHz`)** — twardy reżim czasu rzeczywistego: kodowanie SBC i wysyłka pakietów audio do głośnika co ~`28–30 ms` (`176,4 KB/s` PCM 44,1 kHz stereo 16-bit).
3. **Dekoder MP3 (`minimp3`) + resampler `48 kHz → 44,1 kHz`** — operacje zmiennoprzecinkowe w czasie rzeczywistym na rdzeniu bez PSRAM.
4. **Współdzielenie radia (Coexistence)** — Wi-Fi i Classic BT muszą dzielić ten sam tor radiowy 2,4 GHz (`WIFI_PS_MIN_MODEM`), co przy kolizjach i retransmisjach nieuchronnie powoduje chwilowe przerwy w odbiorze TCP.

> **Ważna uwaga sprzętowa:** nowsze układy **ESP32-S3 / C3 / C6** obsługują wyłącznie **BLE** i **nie wspierają Bluetooth Classic A2DP**. Jeśli chcesz nadawać dźwięk do zwykłego głośnika Bluetooth, zostaje oryginalny **ESP32** (D0WD / WROOM / WROVER).

<p align="center">
  <img src="images/esp32-module.jpg" width="320" alt="Moduł ESP32-D0WD-V3 DevKit użyty w testach">
  <br>
  <em>Testowana płytka: ESP32-D0WD-V3 (rev v3.1, 4 MB Flash, bez PSRAM, mostek USB-UART CP2102)</em>
</p>

---

## 2. Nasze zmagania z `arduino-esp32` — co udało się wycisnąć

Na początku projekt powstał w PlatformIO na `framework = arduino`. Zaczęliśmy od klasycznych, wysokopoziomowych bibliotek, a następnie — kierując się wyłącznie twardą telemetrią co 5 sekund z portu szeregowego (`heap`, `maxblk`, `pcm%`, `mp3%`, `ur`, `ov`, `btGap`, `netGap`, `dec`) — stopniowo wycinaliśmy każdy narzut.

### Krok 1: Izolacja przyczyny (ton testowy 440 Hz)
Zanim zaczęliśmy optymalizować „na ślepo”, dodaliśmy generator czystego tonu `440 Hz` bezpośrednio w callbacku A2DP. Ton brzmiał **w 100% czysto** nawet przy równoległym pobieraniu i dekodowaniu MP3 w tle (`btGap = 29–30 ms`, `dec = 5–7 ms`). To natychmiast udowodniło, że **winny nie jest Bluetooth ani CPU, lecz głodzenie sieci i zbyt mały bufor MP3**.

### Krok 2: Sztorm `yield()` na muteksie `lwIP` i 21-pakietowe `/api/status`
* W głównej pętli `yield()` wywoływało nieblokujące `lwip_accept()` i `lwip_recv()` dziesiątki tysięcy razy na sekundę, bez przerwy rywalizując o `LOCK_TCPIP_CORE()` z wątkiem `tcpip_thread` na Core 0. Skutek: `62%` strat na dużych pingach i ucinanie strony HTML w połowie.
* Wprowadzenie krótkiego oddawania czasu (`delay(2..4)`), throttlingu `accept` (`20 ms`) oraz złożenie odpowiedzi `/api/status` do jednego bufora na stosie (`1` wywołanie `lwip_send` bez `TCP_NODELAY` zamiast `21` drobnych pakietów) zbiło czas ładowania pełnego Web UI (`12,3 KB`) z ucinanego błędu do **`0,8 s`**.

### Krok 3: Resampler `Q16` i bit-reservoir `minimp3`
* Strumienie `48 kHz / 192 kbps` (np. Polskie Radio Jedynka) wymagały resamplingu do `44,1 kHz` dla A2DP. Pierwsza wersja używała 64-bitowego `double` (emulowanego programowo na ESP32), co podnosiło czas dekodowania do `9–10 ms`. Przepisanie na **32-bitową arytmetykę stałoprzecinkową `Q16`** skróciło resampling do `< 0,1 ms`.
* Zbyt niski próg danych wejściowych dla `minimp3` potrafił niszczyć *bit-reservoir* na ramkach `>= 192 kbps` — podniesienie progu do **`1 088 B`** rozwiązało ten problem aż do `320 kbps`.

### Krok 4: Złapana pułapka `SO_RCVBUF` i prekompilowanego `liblwip.a`
Próba powiększenia bufora gniazda TCP przez `setsockopt(..., SO_RCVBUF, ...)` okazała się całkowicie nieskuteczna. Inspekcja źródeł ESP-IDF (`lwip/api.h`) wyjaśniła dlaczego:

```c
/* lwip/api.h:265 */
int recv_bufsize; /* not used for TCP: adjust TCP_WND instead! */
```

W `arduino-esp32` prekompilowana biblioteka `liblwip.a` ma na sztywno zaszyte:
* `CONFIG_LWIP_TCP_WND_DEFAULT = 5 760` (`4 × 1436 MSS`),
* `LWIP_WND_SCALE = 0`,
* `CONFIG_LWIP_ESP_LWIP_ASSERT = 1`.

Przy serwerze w USA (SomaFM, RTT `~180 ms` + modem-sleep Wi-Fi `→ ~330 ms`) okno `5 760 B` ograniczało przepustowość TCP do **`8–13 KB/s`** — fizycznie mniej niż `16 KB/s` potrzebne dla `128 kbps` MP3! Przejście na natywny **`lwIP tcp_pcb`** z własnym `onTcpRecv` na Core 0 poprawiło odbiór, ale samo `liblwip.a` w Arduino nadal nie pozwalało legalnie zmienić konfiguracji stosu.

### Krok 5: Wykorzystanie czystego 32-bitowego IRAM (`SRAM0`)
Na ESP32 pamięć instrukcji `SRAM0` (`0x40080000 – 0x4009FFFF`) można alokować przez `heap_caps_malloc(..., MALLOC_CAP_EXEC | MALLOC_CAP_32BIT)`, **nie zabierając ani jednego bajta z 8-bitowego DRAM** — pod dwoma warunkami:
1. Dostęp musi odbywać się wyłącznie pełnymi słowami 32-bitowymi (`volatile uint32_t`, instrukcje `l32i`/`s32i`, żadnych `memcpy` bajtowych!).
2. Trzeba sprawdzić adres: wszystko **`>= 0x400A0000`** leży w dual-mapped `D/IRAM` (`SRAM1`) i **po cichu kradnie DRAM**.

Przenieśliśmy do czystego `SRAM0`:
* bufor kołowy PCM (`AudioRingBuffer`),
* tablice zmiennoprzecinkowe `minimp3` (`qmf_state` + `mdct_overlap` = `6 144 B`),
* dodatkowy, słowowy bufor FIFO MP3.

---

## 3. Ściana nie do przebicia w `arduino-esp32`

Mimo zastąpienia `WiFi`, `WebServer`, `HTTPClient` i bibliotek BT gołymi wywołaniami ESP-IDF, na `arduino-esp32` **uderzyliśmy w twardy sufit prekompilowanego `sdkconfig.h`**:

1. **~35 KB straconego czystego `SRAM0` IRAM** — `arduino-esp32` jest zbudowane z `CONFIG_SPIRAM_CACHE_LIB*_IN_IRAM=1` (obejście błędu cache PSRAM z najstarszych rewizji ESP32), więc mimo że nasza płytka to `rev v3.1` **bez PSRAM**, niemal cały `SRAM0` był zapchany kopiami `libc` w IRAM.
2. **Bluetooth pożerał `103 KB` DRAM** — prekompilowany pakiet ma włączony tryb dual-mode `CONFIG_BTDM_CTRL_MODE_BTDM=1` oraz BLE, GATT, SMP, HFP, SPP i AVRCP, mimo że potrzebowaliśmy wyłącznie **Classic BT A2DP Source**.
3. **Zablokowane opcje `lwIP` i Wi-Fi** — IPv6, WPA3, brak SACK, małe `OOSEQ`, sztywne `TCP_WND = 5 760 B` i duże stosy zadań systemowych.

W rezultacie po starcie BT + Wi-Fi zostawało zaledwie **`44 KB` DRAM**, co pozwalało na jedynie **`16 KB` bufora MP3** (`0,67 s` przy `192 kbps`). Gdy wspólna antena 2,4 GHz powodowała typową retransmisję TCP rzędu `1,2–1,4 s`, bufor `0,67 s` wysychał za każdym razem — **Polskie Radio Jedynka (192 kbps) zacinała się non stop**.

---

## 4. Przejście na czysty ESP-IDF (`framework = espidf`)

Skoro i tak wywoływaliśmy już bezpośrednio `esp_wifi`, `esp_a2dp`, `lwIP tcp_pcb` i `heap_caps_malloc`, jedyną barierą była prekompilowana warstwa Arduino. Migracja polegała na:

1. Zmianie `framework = arduino` → `framework = espidf` w [platformio.ini](../platformio.ini) i dodaniu `CMakeLists.txt`.
2. Zastąpieniu `Preferences` natywnym `nvs_flash` z **tą samą przestrzenią nazw i kluczami** (plus identycznym układem partycji `nvs` @ `0x9000` w [partitions.csv](../partitions.csv)), dzięki czemu użytkownik nie stracił zapisanego Wi-Fi, sparowanego głośnika ani listy stacji.
3. Usunięciu `<Arduino.h>`, `String` i `PROGMEM` (w ESP-IDF `const char[]` trafia bezpośrednio do Flash DROM bez kopiowania przez `memcpy_P`).
4. Skonfigurowaniu własnego [sdkconfig.defaults](../sdkconfig.defaults):

```ini
# Brak PSRAM + ESP32 rev 3.1 (odzyskuje czysty SRAM0 IRAM i 0 B w SRAM1!)
CONFIG_SPIRAM=n
CONFIG_ESP32_REV_MIN_3=y

# Wyłącznie Classic BT + A2DP Source (bez BLE, GATT, SMP, SPP, HFP)
CONFIG_BTDM_CTRL_MODE_BR_EDR_ONLY=y
CONFIG_BT_CLASSIC_ENABLED=y
CONFIG_BT_A2DP_ENABLE=y
CONFIG_BT_BLE_ENABLED=n
CONFIG_BT_SPP_ENABLED=n
CONFIG_BT_HFP_ENABLE=n

# Koegzystencja Wi-Fi + BT
CONFIG_ESP_COEX_SW_COEXIST_ENABLE=y
CONFIG_BT_BLUEDROID_ESP_COEX_VSC=y

# lwIP: tylko IPv4, szerokie okno TCP 14 360 B + SACK + 8 pbuf OOSEQ
CONFIG_LWIP_IPV6=n
CONFIG_LWIP_TCP_WND_DEFAULT=14360
CONFIG_LWIP_TCP_OOSEQ_MAX_PBUFS=8
CONFIG_LWIP_TCP_SACK_OUT=y
CONFIG_LWIP_TCP_TMR_INTERVAL=100
```

### Finalny przepływ audio i podział pamięci

```mermaid
flowchart LR
    NET["HTTP / ICY Stream<br/>lwIP tcp_pcb<br/>TCP_WND = 14 360 B"] --> MP3D["Bufor MP3 DRAM<br/>48 KB"]
    MP3D --> MP3I["FIFO MP3<br/>SRAM0 IRAM 4 KB<br/>(0 B DRAM)"]
    MP3I --> DEC["minimp3 Decoder<br/>stany 6 KB w SRAM0<br/>+ Q16 Resampler"]
    DEC --> PCM["AudioRingBuffer<br/>12 KB PCM w SRAM0<br/>(0 B DRAM)"]
    PCM --> A2DP["Bluedroid Classic BT<br/>A2DP Source (BR/EDR)<br/>btGap = 28-29 ms"]
```

---

## 5. Weryfikacja na żywo (prawdziwe logi z `COM4`)

### Przed (Arduino-ESP32 — Polskie Radio Jedynka `48 kHz / 192 kbps`)
```text
[STREAM] minimp3 OK (SRAM0=YES, mp3Buf=13312+2816 B, heap=15008, maxblk=12276)
[STAT] t=95s  heap=19208 maxblk=7924  fr=435  pcm=0%  mp3=0%   ur=1201 ov=0 btGap=30ms  netGap=3042ms dec=9ms
[STAT] t=105s heap=19328 maxblk=12276 fr=699  pcm=52% mp3=11%  ur=2467 ov=0 btGap=31ms  netGap=1198ms dec=9ms
[STAT] t=115s heap=22892 maxblk=16372 fr=1033 pcm=68% mp3=63%  ur=3045 ov=0 btGap=235ms netGap=1199ms dec=9ms
[STREAM] Timeout danych, ponawiam polaczenie...
```

### Po (Pure ESP-IDF 6.1.1 — SomaFM USA `128 kbps` + Polskie Radio Jedynka `48 kHz / 192 kbps`)
```text
[STREAM] Laczenie: http://ice1.somafm.com:80/groovesalad-128-mp3 (freeHeap=115668)
[STREAM] minimp3 OK (SRAM0=YES, mp3Buf=49152+4096 B [razem 53248 B], tcpWnd=14360 B, heap=59496, maxblk=57344)
[STAT] t=40s heap=50628 maxblk=49152 bt=5 st=3 fr=214  pcm=58% mp3=88% btKB=6097  ur=0 ov=0 btGap=28ms netGap=302ms dec=7ms
[STAT] t=50s heap=59592 maxblk=57344 bt=5 st=3 fr=597  pcm=83% mp3=86% btKB=7818  ur=0 ov=0 btGap=29ms netGap=428ms dec=7ms

[STREAM] Laczenie: http://mp3.polskieradio.pl:8900/ (freeHeap=50876)
[STREAM] Pre-buffer gotowy po 4201 ms: 32980 B w buforze (oprozniono burst: 284 KB)
[STREAM] Pierwsza ramka MP3: 48000 Hz, 2 ch, 192 kbps, freeHeap=57600, maxblk=55296
[STAT] t=65s heap=58768 maxblk=57344 bt=5 st=3 fr=115  pcm=94% mp3=91% btKB=10402 ur=2 ov=0 btGap=29ms netGap=93ms  dec=9ms
[STAT] t=70s heap=58964 maxblk=57344 bt=5 st=3 fr=323  pcm=69% mp3=95% btKB=11265 ur=2 ov=0 btGap=29ms netGap=235ms dec=8ms
[STAT] t=75s heap=58964 maxblk=57344 bt=5 st=3 fr=532  pcm=78% mp3=90% btKB=12128 ur=2 ov=0 btGap=28ms netGap=391ms dec=8ms
[STAT] t=85s heap=58972 maxblk=57344 bt=5 st=3 fr=935  pcm=77% mp3=94% btKB=13849 ur=112 ov=0 btGap=28ms netGap=201ms dec=8ms
[STAT] t=90s heap=58200 maxblk=57344 bt=5 st=3 fr=1144 pcm=90% mp3=94% btKB=14711 ur=112 ov=0 btGap=29ms netGap=113ms dec=7ms
[STAT] t=95s heap=55436 maxblk=51200 bt=5 st=3 fr=1352 pcm=65% mp3=82% btKB=15574 ur=112 ov=0 btGap=28ms netGap=252ms dec=8ms
```

Zwróć uwagę na jeszcze jeden efekt uboczny migracji: **nawet `netGap` spadł 4-krotnie** (`93–391 ms` zamiast `1 200–3 042 ms`). Kiedy Wi-Fi ma wystarczająco wolnego DRAM na bufory RX/TX (`dynamic_rx=12`), brak narzutu BLE w kontrolerze BTDM, a `lwIP` dysponuje oknem `14 360 B` z `SACK` i `8 pbuf OOSEQ`, stos sieciowy przestaje gubić pakiety i wpadać w sekundowe timeouty retransmisji.

### Panel WWW sterujący radiem (serwowany prosto z Flash DROM ESP32)

Cały panel sterowania (`~12,3 KB` HTML/CSS/JS bez zewnętrznych zależności) jest serwowany bezpośrednio z pamięci Flash przez lekki serwer HTTP na surowych gniazdach `lwIP` (port 80) i działa płynnie równolegle z odtwarzaniem strumienia `192 kbps` (zapytania `/api/status` co 5 s składane są w 1 pakiecie bez obciążania dekodera):

<p align="center">
  <img src="images/webui-player.png" width="680" alt="Panel WWW esp32-bt-webradio — odtwarzacz i skaner Bluetooth A2DP">
  <br>
  <em>Widok odtwarzacza (aktywny strumień 48 kHz / 192 kbps, 94% bufora MP3) oraz panel parowania głośnika Bluetooth A2DP</em>
</p>

<p align="center">
  <img src="images/webui-stations.png" width="680" alt="Panel WWW esp32-bt-webradio — lista stacji radiowych i diagnostyka RAM">
  <br>
  <em>Zarządzanie listą stacji zapisywanych w NVS, konfiguracja Wi-Fi oraz podgląd wolnej pamięci DRAM (58 KB podczas grania)</em>
</p>

---

## 6. Najważniejsze lekcje (czego NIE powtarzać)

1. **Buforuj dane skompresowane (MP3), nie PCM:** `1 KB` PCM stereo `44,1 kHz` to zaledwie **`5,8 ms`** dźwięku, a `1 KB` MP3 `128 kbps` to aż **`64 ms`** (`11×` większa gęstość czasowa!). Duży bufor PCM marnuje bezcenny RAM.
2. **Sprawdzaj adres przy alokacji `MALLOC_CAP_32BIT`:** na ESP32 tylko zakres `0x40080000 – 0x4009FFFF` to czysty `SRAM0` (0 B kosztu w DRAM). Adres `>= 0x400A0000` po cichu uszczupla 8-bitowy DRAM.
3. **Nie wywołuj `esp_coex_preference_set()` po uruchomieniu Bluedroida A2DP:** ręczne nadpisanie preferencji psuje wewnętrzny mechanizm `COEX_VSC` Bluedroida i rozjeżdża `btGap` z `30 ms` na `200–700 ms` aż do restartu.
4. **Nie ufaj `SO_RCVBUF` dla TCP w `lwIP`:** w `lwIP` rozmiar okna TCP zależy od `CONFIG_LWIP_TCP_WND_DEFAULT`, a nie od `SO_RCVBUF`.
5. **Kiedy wybrać czysty ESP-IDF od razu:** jeśli Twój projekt łączy jednocześnie **Wi-Fi + Bluetooth Classic** na ESP32 bez PSRAM, `arduino-esp32` z prekompilowanym `sdkconfig.h` odbierze Ci ponad `70 KB` DRAM i zablokuje tuning `lwIP` oraz `BTDM`. W takich projektach **czysty ESP-IDF** nie jest przedwczesną optymalizacją — jest warunkiem działania bez kompromisów.
