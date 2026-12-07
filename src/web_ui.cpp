#include "web_ui.h"

#include <errno.h>
#include <fcntl.h>
#include <lwip/sockets.h>
#include <stdarg.h>

#include "idf_compat.h"
#include "radio_config.h"
#include "wifi_lean.h"

static const char INDEX_HTML[] = R"rawliteral(
<!DOCTYPE html>
<html lang="pl">
<head>
<meta charset="UTF-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>esp32-bt-webradio</title>
<style>
:root{--bg:#0f172a;--card:#1e293b;--card2:#263449;--txt:#f8fafc;--muted:#94a3b8;--acc:#38bdf8;--ok:#22c55e;--warn:#f59e0b;--err:#ef4444;--r:14px}
*{box-sizing:border-box;margin:0;padding:0}
body{font-family:system-ui,-apple-system,Segoe UI,Roboto,sans-serif;background:var(--bg);color:var(--txt);padding:14px;max-width:760px;margin:0 auto;line-height:1.45}
header{display:flex;justify-content:space-between;align-items:center;margin-bottom:14px;flex-wrap:wrap;gap:8px}
h1{font-size:1.25rem;display:flex;align-items:center;gap:8px}
.badge{font-size:.75rem;padding:4px 10px;border-radius:999px;background:var(--card2);color:var(--muted)}
.badge.ok{background:rgba(34,197,94,.18);color:#86efac}
.badge.warn{background:rgba(245,158,11,.18);color:#fde047}
.badge.err{background:rgba(239,68,68,.18);color:#fca5a5}
.card{background:var(--card);border-radius:var(--r);padding:16px;margin-bottom:14px;box-shadow:0 6px 20px rgba(0,0,0,.25)}
.card h2{font-size:1rem;color:var(--acc);margin-bottom:12px;display:flex;justify-content:space-between;align-items:center}
.now-station{font-size:1.35rem;font-weight:700;margin-bottom:4px}
.now-track{font-size:.95rem;color:#cbd5e1;min-height:1.35em;margin-bottom:10px}
.meta{font-size:.8rem;color:var(--muted);display:flex;gap:12px;flex-wrap:wrap;margin-bottom:12px}
.controls{display:flex;gap:8px;flex-wrap:wrap;margin-bottom:14px}
button{border:none;border-radius:10px;padding:10px 14px;font-size:.9rem;font-weight:600;cursor:pointer;background:var(--card2);color:var(--txt);transition:.15s}
button:hover{filter:brightness(1.15)}
button.primary{background:var(--acc);color:#0f172a}
button.danger{background:rgba(239,68,68,.22);color:#fca5a5}
button.small{padding:6px 10px;font-size:.8rem}
.vol-row{display:flex;align-items:center;gap:10px}
input[type=range]{flex:1;accent-color:var(--acc);height:6px}
.bar{height:6px;background:var(--card2);border-radius:999px;overflow:hidden;margin-top:8px}
.bar>div{height:100%;background:var(--acc);width:0;transition:width .3s}
.list{display:flex;flex-direction:column;gap:8px;margin-bottom:12px}
.item{display:flex;align-items:center;justify-content:space-between;gap:8px;padding:10px 12px;border-radius:10px;background:var(--card2)}
.item.active{outline:2px solid var(--acc);background:rgba(56,189,248,.14)}
.item-info{flex:1;min-width:0;cursor:pointer}
.item-title{font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.item-sub{font-size:.76rem;color:var(--muted);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.row{display:flex;gap:8px;flex-wrap:wrap}
input[type=text],input[type=password]{flex:1;min-width:160px;padding:9px 12px;border-radius:10px;border:1px solid #334155;background:#0f172a;color:var(--txt);font-size:.9rem}
.hint{font-size:.78rem;color:var(--muted);margin-top:6px}
#toast{position:fixed;bottom:16px;right:16px;background:#0284c7;color:#fff;padding:10px 16px;border-radius:10px;font-size:.85rem;display:none;box-shadow:0 8px 24px rgba(0,0,0,.4)}
</style>
</head>
<body>
<header>
  <h1>&#128251; esp32-bt-webradio</h1>
  <div class="row">
    <span id="wifiBadge" class="badge">Wi-Fi...</span>
    <span id="btBadge" class="badge">BT...</span>
  </div>
</header>

<section class="card">
  <h2><span>Odtwarzacz</span><span id="streamBadge" class="badge">Zatrzymane</span></h2>
  <div id="nowStation" class="now-station">—</div>
  <div id="nowTrack" class="now-track">Wybierz stację i kliknij Graj</div>
  <div class="meta">
    <span id="audioFmt">Format: —</span>
    <span id="bufInfo">Bufor: 0%</span>
    <span id="errInfo" style="color:#fca5a5"></span>
  </div>
  <div class="controls">
    <button onclick="apiPost('/api/prev')">&#9198; Poprzednia</button>
    <button class="primary" onclick="playCurrent()">&#9654; Graj</button>
    <button onclick="apiPost('/api/stop')">&#9209; Stop</button>
    <button onclick="apiPost('/api/next')">&#9197; Następna</button>
    <button id="muteBtn" onclick="toggleMute()">&#128266; Wycisz</button>
  </div>
  <div class="vol-row">
    <span>Głośność:</span>
    <input id="volSlider" type="range" min="0" max="100" value="70" oninput="onVolSlide(this.value)" onchange="sendVol(this.value)">
    <strong id="volVal" style="min-width:42px;text-align:right">70%</strong>
  </div>
  <div class="bar"><div id="bufBar"></div></div>
</section>

<section class="card">
  <h2><span>Głośnik Bluetooth (A2DP)</span><span id="btTarget" class="badge">Brak</span></h2>
  <div class="controls">
    <button class="primary" id="scanBtn" onclick="startBtScan()">&#128269; Skanuj głośniki BT</button>
    <button class="danger" onclick="apiPost('/api/bt/disconnect')">Rozłącz</button>
  </div>
  <div id="btList" class="list"></div>
  <div class="row">
    <input id="btManual" type="text" placeholder="Nazwa głośnika lub MAC (np. JBL Flip 5)">
    <button onclick="connectManualBt()">Połącz</button>
  </div>
  <div class="hint">Upewnij się, że głośnik Bluetooth jest włączony i w trybie parowania.</div>
</section>

<section class="card">
  <h2><span>Stacje radiowe</span><button class="small" onclick="resetStations()">Przywróć domyślne</button></h2>
  <div id="stationList" class="list"></div>
  <div class="row">
    <input id="stName" type="text" placeholder="Nazwa stacji">
    <input id="stUrl" type="text" placeholder="http://adres-strumienia.mp3">
    <button class="primary" onclick="addStation()">+ Dodaj</button>
  </div>
  <div class="hint">Zalecane strumienie <code>http://</code> MP3 (64–192 kbps).</div>
</section>

<section class="card">
  <h2><span>Konfiguracja Wi-Fi i diagnostyka</span><span id="heapInfo" class="badge">RAM: —</span></h2>
  <div class="row" style="margin-bottom:8px">
    <input id="wifiSsid" type="text" placeholder="Nazwa sieci Wi-Fi (SSID)">
    <input id="wifiPass" type="password" placeholder="Hasło Wi-Fi">
    <button class="primary" onclick="saveWifi()">Zapisz i restartuj</button>
  </div>
  <div id="sysInfo" class="hint">IP: —</div>
</section>

<div id="toast"></div>

<script>
let state = {stationIndex:0, muted:false, scanning:false, stations:[]};
let volDragging = false;

function toast(msg){
  const t = document.getElementById('toast');
  t.textContent = msg;
  t.style.display = 'block';
  clearTimeout(t._tm);
  t._tm = setTimeout(()=>t.style.display='none', 2600);
}

async function apiPost(url, params={}){
  const body = new URLSearchParams(params);
  const r = await fetch(url, {method:'POST', body});
  const txt = await r.text();
  if(!r.ok) toast('Błąd: ' + txt);
  await refreshStatus();
  return r.ok;
}

function playCurrent(){ apiPost('/api/play', {index: state.stationIndex}); }
function playStation(i){ apiPost('/api/play', {index: i}); }
function toggleMute(){ apiPost('/api/mute', {muted: state.muted ? '0' : '1'}); }
function onVolSlide(v){ volDragging=true; document.getElementById('volVal').textContent=v+'%'; }
async function sendVol(v){ volDragging=false; await apiPost('/api/volume', {value:v}); }

async function addStation(){
  const name = document.getElementById('stName').value.trim();
  const url = document.getElementById('stUrl').value.trim();
  if(!name || !url){ toast('Podaj nazwę i adres http://'); return; }
  if(await apiPost('/api/stations/add', {name, url})){
    document.getElementById('stName').value='';
    document.getElementById('stUrl').value='';
    toast('Dodano stację');
  }
}

async function delStation(i){
  if(await apiPost('/api/stations/delete', {index:i})) toast('Usunięto stację');
}

async function resetStations(){
  if(await apiPost('/api/stations/reset')) toast('Przywrócono domyślne stacje');
}

async function startBtScan(){
  toast('Skanowanie Bluetooth (ok. 10 s)...');
  await apiPost('/api/bt/scan');
  pollBtDevices();
}

async function pollBtDevices(){
  const r = await fetch('/api/bt/devices');
  if(!r.ok) return;
  const data = await r.json();
  const box = document.getElementById('btList');
  box.innerHTML = '';
  if(data.devices.length === 0){
    box.innerHTML = '<div class="hint">' + (data.scanning ? 'Szukanie urządzeń Bluetooth...' : 'Brak wykrytych urządzeń. Włącz tryb parowania w głośniku i kliknij Skanuj.') + '</div>';
  } else {
    data.devices.forEach(d=>{
      const el = document.createElement('div');
      el.className = 'item';
      const icon = d.audio ? '&#128266; ' : '&#128246; ';
      el.innerHTML = `<div class="item-info"><div class="item-title">${icon}${esc(d.name)}</div><div class="item-sub">${esc(d.mac)} | RSSI ${d.rssi} dBm</div></div><button class="small primary" onclick="connectBt('${esc(d.mac)}','${esc(d.name)}')">Połącz</button>`;
      box.appendChild(el);
    });
  }
  if(data.scanning) setTimeout(pollBtDevices, 1800);
}

async function connectBt(mac, name){
  toast('Łączenie z ' + (name || mac) + '...');
  await apiPost('/api/bt/connect', {mac, name});
}

async function connectManualBt(){
  const val = document.getElementById('btManual').value.trim();
  if(!val){ toast('Wpisz nazwę lub MAC głośnika'); return; }
  toast('Łączenie z ' + val + '...');
  await apiPost('/api/bt/connect', {name: val});
}

async function saveWifi(){
  const ssid = document.getElementById('wifiSsid').value.trim();
  const pass = document.getElementById('wifiPass').value;
  if(!ssid){ toast('Podaj nazwę sieci Wi-Fi'); return; }
  toast('Zapisywanie Wi-Fi i restart ESP32...');
  await apiPost('/api/wifi', {ssid, pass});
}

function esc(s){
  return String(s||'').replace(/[&<>"']/g, c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
}

async function refreshStatus(){
  try{
    const r = await fetch('/api/status');
    if(!r.ok) return;
    const d = await r.json();
    state = d;

    document.getElementById('nowStation').textContent = d.stationName || '—';
    document.getElementById('nowTrack').textContent = d.nowPlaying || (d.playing ? 'Ładowanie metadanych...' : 'Zatrzymane');
    document.getElementById('audioFmt').textContent = d.sampleRate ? `Format: MP3 ${d.bitrate} kbps / ${d.sampleRate} Hz` : 'Format: —';
    document.getElementById('bufInfo').textContent = `Bufor: ${d.bufferPct}%`;
    document.getElementById('bufBar').style.width = d.bufferPct + '%';
    document.getElementById('errInfo').textContent = d.lastError || '';

    const sb = document.getElementById('streamBadge');
    sb.textContent = d.streamState;
    sb.className = 'badge ' + (d.playing ? 'ok' : (d.lastError ? 'err' : ''));

    const wb = document.getElementById('wifiBadge');
    wb.textContent = d.apMode ? 'Tryb AP: ' + d.ip : `Wi-Fi: ${d.wifiSsid} (${d.wifiRssi} dBm)`;
    wb.className = 'badge ' + (d.apMode ? 'warn' : 'ok');

    const bb = document.getElementById('btBadge');
    bb.textContent = 'BT: ' + d.btState;
    bb.className = 'badge ' + (d.btConnected ? 'ok' : (d.btScanning ? 'warn' : ''));

    document.getElementById('btTarget').textContent = d.btName || d.btMac || 'Brak';
    document.getElementById('scanBtn').textContent = d.btScanning ? '⏳ Skanowanie...' : '🔍 Skanuj głośniki BT';

    if(!volDragging){
      document.getElementById('volSlider').value = d.volume;
      document.getElementById('volVal').textContent = d.volume + '%';
    }
    document.getElementById('muteBtn').textContent = d.muted ? '🔇 Wyciszone' : '🔊 Wycisz';
    document.getElementById('heapInfo').textContent = `Wolny RAM: ${Math.round(d.freeHeap/1024)} KB`;
    document.getElementById('sysInfo').textContent = `IP: ${d.ip} | Uptime: ${Math.floor(d.uptimeMs/1000)} s`;

    const sl = document.getElementById('stationList');
    sl.innerHTML = '';
    d.stations.forEach((st, idx)=>{
      const el = document.createElement('div');
      el.className = 'item' + (idx === d.stationIndex ? ' active' : '');
      el.innerHTML = `<div class="item-info" onclick="playStation(${idx})"><div class="item-title">${esc(st.name)}</div><div class="item-sub">${esc(st.url)}</div></div><button class="small danger" onclick="delStation(${idx})">&#10005;</button>`;
      sl.appendChild(el);
    });
  }catch(e){}
}

refreshStatus();
pollBtDevices();
setInterval(refreshStatus, 5000);
</script>
</body>
</html>
)rawliteral";

std::string RadioWebUI::jsonEscape(const std::string &s) {
  std::string out;
  out.reserve(s.size() + 4);
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    switch (c) {
      case '\"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if ((uint8_t)c >= 0x20) out += c;
        break;
    }
  }
  return out;
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

std::string RadioWebUI::urlDecode(const std::string &s) {
  std::string out;
  out.reserve(s.size());
  for (size_t i = 0; i < s.size(); ++i) {
    char c = s[i];
    if (c == '+') {
      out += ' ';
    } else if (c == '%' && i + 2 < s.size()) {
      int h1 = hexVal(s[i + 1]);
      int h2 = hexVal(s[i + 2]);
      if (h1 >= 0 && h2 >= 0) {
        out += (char)((h1 << 4) | h2);
        i += 2;
      } else {
        out += c;
      }
    } else {
      out += c;
    }
  }
  return out;
}

std::string RadioWebUI::getFormParam(const std::string &body, const char *key) {
  std::string k = std::string(key) + "=";
  size_t start = 0;
  while (start <= body.size()) {
    size_t amp = body.find('&', start);
    std::string pair = (amp != std::string::npos)
                           ? body.substr(start, amp - start)
                           : body.substr(start);
    if (strStartsWith(pair, k.c_str())) {
      return urlDecode(pair.substr(k.size()));
    }
    if (amp == std::string::npos) break;
    start = amp + 1;
  }
  return "";
}

static char gHttpReqBuf[1024];

void RadioWebUI::begin(RadioStorage *storage, BtAudioSource *bt,
                       RadioStream *stream, AudioRingBuffer *ring,
                       bool apMode) {
  storage_ = storage;
  bt_ = bt;
  stream_ = stream;
  ring_ = ring;
  apMode_ = apMode;

  listenFd_ = lwip_socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listenFd_ < 0) {
    printf("[WEB] Blad tworzenia gniazda serwera HTTP!\n");
    return;
  }
  int yes = 1;
  lwip_setsockopt(listenFd_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));

  struct sockaddr_in addr = {};
  addr.sin_family = AF_INET;
  addr.sin_port = htons(80);
  addr.sin_addr.s_addr = htonl(INADDR_ANY);

  if (lwip_bind(listenFd_, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
      lwip_listen(listenFd_, 2) != 0) {
    printf("[WEB] Blad bind/listen na porcie 80!\n");
    lwip_close(listenFd_);
    listenFd_ = -1;
    return;
  }

  int flags = lwip_fcntl(listenFd_, F_GETFL, 0);
  lwip_fcntl(listenFd_, F_SETFL, flags | O_NONBLOCK);
  printf("[WEB] Lekki serwer HTTP (lwIP) uruchomiony na porcie 80.\n");
}

void RadioWebUI::closePending() {
  if (clientFd_ >= 0) {
    lwip_close(clientFd_);
    clientFd_ = -1;
  }
}

void RadioWebUI::loop() {
  if (listenFd_ < 0) return;

  if (clientFd_ < 0) {
    uint32_t now = idfMillis();
    if (now - lastAcceptPollMs_ < 20) return;
    lastAcceptPollMs_ = now;
    struct sockaddr_in cli = {};
    socklen_t cliLen = sizeof(cli);
    int fd = lwip_accept(listenFd_, (struct sockaddr *)&cli, &cliLen);
    if (fd < 0) return;
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 350000;
    lwip_setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    clientFd_ = fd;
    clientSinceMs_ = idfMillis();
  }

  int r = lwip_recv(clientFd_, gHttpReqBuf, sizeof(gHttpReqBuf) - 1, MSG_DONTWAIT);
  if (r < 0) {
    if (errno == EWOULDBLOCK || errno == EAGAIN) {
      if (idfMillis() - clientSinceMs_ > 500) closePending();
      return;
    }
    closePending();
    return;
  }
  if (r == 0) {
    closePending();
    return;
  }
  gHttpReqBuf[r] = '\0';

  handleRequest(clientFd_, gHttpReqBuf, (size_t)r);
  closePending();
}

bool RadioWebUI::sendAll(int fd, const void *data, size_t len,
                         uint32_t maxDurationMs) {
  const uint8_t *p = (const uint8_t *)data;
  size_t off = 0;
  uint32_t startMs = idfMillis();
  while (off < len) {
    if (idfMillis() - startMs > maxDurationMs) return false;
    int w = lwip_send(fd, p + off, len - off, 0);
    if (w <= 0) return false;
    off += (size_t)w;
  }
  return true;
}

bool RadioWebUI::sendStr(int fd, const char *s) {
  if (!s || !s[0]) return true;
  return sendAll(fd, s, strlen(s));
}

bool RadioWebUI::sendFmt(int fd, const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  if (n > 0) {
    size_t len = (size_t)n;
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    return sendAll(fd, buf, len);
  }
  return true;
}

void RadioWebUI::sendText(int fd, int code, const char *ct, const char *body) {
  const char *msg = (code == 200) ? "OK" : (code == 400 ? "Bad Request" : "Error");
  size_t blen = strlen(body);
  char txBuf[512];
  int n = snprintf(
      txBuf, sizeof(txBuf),
      "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %u\r\nConnection: close\r\n\r\n%s",
      code, msg, ct, (unsigned)blen, body);
  if (n > 0) {
    size_t total = (size_t)n < sizeof(txBuf) ? (size_t)n : sizeof(txBuf) - 1;
    sendAll(fd, txBuf, total, 400);
  }
}

void RadioWebUI::sendHtml(int fd) {
  size_t total = strlen(INDEX_HTML);
  if (!sendFmt(fd,
               "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: %u\r\nConnection: close\r\n\r\n",
               (unsigned)total)) {
    return;
  }
  // INDEX_HTML leży w Flash DROM: wysyłamy bezpośrednio po ~1400 B bez kopiowania w RAM,
  // między segmentami wywołując stream_->loop(), aby radio grało bez przerwy.
  uint32_t t0 = idfMillis();
  size_t off = 0;
  while (off < total) {
    if (idfMillis() - t0 > 1800) break;
    size_t n = std::min((size_t)1400, total - off);
    if (!sendAll(fd, INDEX_HTML + off, n, 400)) break;
    off += n;
    if (stream_ && stream_->isPlaying()) stream_->loop();
  }
}

static void appendFmt(char *buf, size_t cap, size_t &pos, const char *fmt, ...) {
  if (pos + 1 >= cap) return;
  va_list ap;
  va_start(ap, fmt);
  int n = vsnprintf(buf + pos, cap - pos, fmt, ap);
  va_end(ap);
  if (n > 0) {
    size_t add = (size_t)n;
    if (pos + add >= cap) pos = cap - 1;
    else pos += add;
  }
}

void RadioWebUI::sendStatus(int fd) {
  std::string ip = wifiLeanGetIp();
  std::string ssid = apMode_ ? std::string(AP_SSID) : wifiLeanGetSsid();
  int rssi = apMode_ ? 0 : wifiLeanGetRssi();
  const auto &stations = storage_->getStations();
  int idx = storage_->getStationIndex();
  std::string curName = stream_->getStationName();
  if (curName.empty() && idx >= 0 && idx < (int)stations.size()) {
    curName = stations[idx].name;
  }

  // Bufor 2304 B na stosie radio_main (0 B stałego DRAM; minimp3 nie działa w tym miejscu)
  char txBuf[2304];
  size_t pos = 0;
  appendFmt(txBuf, sizeof(txBuf), pos,
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
            "{\"apMode\":%s,\"ip\":\"%s\",\"mdns\":\"%s\",\"wifiSsid\":\"%s\","
            "\"wifiRssi\":%d,\"freeHeap\":%lu,\"uptimeMs\":%lu,\"btState\":\"%s\","
            "\"btConnected\":%s,\"btScanning\":%s,\"btName\":\"%s\",\"btMac\":\"%s\","
            "\"volume\":%u,\"muted\":%s,\"playing\":%s,\"streamState\":\"%s\","
            "\"stationIndex\":%d,\"stationName\":\"%s\",\"nowPlaying\":\"%s\","
            "\"lastError\":\"%s\",\"sampleRate\":%d,\"bitrate\":%d,\"bufferPct\":%u,"
            "\"stations\":[",
            apMode_ ? "true" : "false", jsonEscape(ip).c_str(), MDNS_HOSTNAME,
            jsonEscape(ssid).c_str(), rssi, (unsigned long)idfFreeDram(),
            (unsigned long)idfMillis(), jsonEscape(bt_->getStateText()).c_str(),
            bt_->isConnected() ? "true" : "false",
            bt_->isScanning() ? "true" : "false",
            jsonEscape(bt_->getConnectedName()).c_str(),
            jsonEscape(bt_->getConnectedMac()).c_str(),
            (unsigned)bt_->getVolume(), bt_->isMuted() ? "true" : "false",
            stream_->isPlaying() ? "true" : "false",
            jsonEscape(stream_->getStateText()).c_str(), idx,
            jsonEscape(curName).c_str(), jsonEscape(stream_->getNowPlaying()).c_str(),
            jsonEscape(stream_->getLastError()).c_str(), stream_->getSampleRate(),
            stream_->getBitrateKbps(), (unsigned)stream_->getMp3BufferPercent());

  for (size_t i = 0; i < stations.size(); ++i) {
    appendFmt(txBuf, sizeof(txBuf), pos,
              "%s{\"name\":\"%s\",\"url\":\"%s\"}",
              (i > 0) ? "," : "",
              jsonEscape(stations[i].name).c_str(),
              jsonEscape(stations[i].url).c_str());
  }
  appendFmt(txBuf, sizeof(txBuf), pos, "]}");
  sendAll(fd, txBuf, pos, 400);
}

void RadioWebUI::sendBtDevices(int fd) {
  auto devs = bt_->getDiscoveredDevices();
  char txBuf[1536];
  size_t pos = 0;
  appendFmt(txBuf, sizeof(txBuf), pos,
            "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nConnection: close\r\n\r\n"
            "{\"scanning\":%s,\"devices\":[",
            bt_->isScanning() ? "true" : "false");
  for (size_t i = 0; i < devs.size(); ++i) {
    appendFmt(txBuf, sizeof(txBuf), pos,
              "%s{\"name\":\"%s\",\"mac\":\"%s\",\"rssi\":%d,\"audio\":%s}",
              (i > 0) ? "," : "",
              jsonEscape(devs[i].name).c_str(), jsonEscape(devs[i].mac).c_str(),
              (int)devs[i].rssi, devs[i].isAudio ? "true" : "false");
  }
  appendFmt(txBuf, sizeof(txBuf), pos, "]}");
  sendAll(fd, txBuf, pos, 400);
}

void RadioWebUI::handleRequest(int fd, const char *rawReq, size_t rawLen) {
  const char *eol = strstr(rawReq, "\r\n");
  if (!eol) eol = strchr(rawReq, '\n');
  if (!eol) return;

  std::string reqLine(rawReq, (size_t)(eol - rawReq));
  size_t sp1 = reqLine.find(' ');
  size_t sp2 = (sp1 != std::string::npos) ? reqLine.find(' ', sp1 + 1) : std::string::npos;
  if (sp1 == std::string::npos || sp2 == std::string::npos) return;

  std::string method = reqLine.substr(0, sp1);
  std::string path = reqLine.substr(sp1 + 1, sp2 - sp1 - 1);
  size_t q = path.find('?');
  std::string query = (q != std::string::npos) ? path.substr(q + 1) : "";
  if (q != std::string::npos) path = path.substr(0, q);

  int contentLen = 0;
  const char *cl = strstr(rawReq, "Content-Length:");
  if (!cl) cl = strstr(rawReq, "content-length:");
  if (cl) contentLen = atoi(cl + 15);

  std::string body;
  const char *hdrEnd = strstr(rawReq, "\r\n\r\n");
  if (hdrEnd) {
    const char *bodyStart = hdrEnd + 4;
    size_t have = rawLen - (size_t)(bodyStart - rawReq);
    if (have > 0) body.assign(bodyStart, have);
  }
  if (contentLen > 0 && contentLen <= 512 && (int)body.size() < contentLen) {
    uint32_t bt = idfMillis();
    char tmp[128];
    while ((int)body.size() < contentLen && idfMillis() - bt < 150) {
      int want = std::min((int)sizeof(tmp), contentLen - (int)body.size());
      int n = lwip_recv(fd, tmp, want, MSG_DONTWAIT);
      if (n > 0) {
        body.append(tmp, (size_t)n);
      } else if (n == 0) {
        break;
      } else {
        if (errno != EWOULDBLOCK && errno != EAGAIN) break;
        idfDelayMs(1);
      }
    }
  }
  if (body.empty() && !query.empty()) body = query;

  if (method == "GET" && path == "/") {
    sendHtml(fd);
  } else if (method == "GET" && path == "/api/status") {
    sendStatus(fd);
  } else if (method == "GET" && path == "/api/bt/devices") {
    sendBtDevices(fd);
  } else if (method == "POST" && path == "/api/play") {
    const auto &stations = storage_->getStations();
    if (stations.empty()) {
      sendText(fd, 400, "text/plain", "Brak stacji");
      return;
    }
    std::string idxStr = getFormParam(body, "index");
    int idx = idxStr.empty() ? storage_->getStationIndex() : atoi(idxStr.c_str());
    if (idx < 0 || idx >= (int)stations.size()) idx = 0;
    storage_->saveStationIndex(idx);
    stream_->play(stations[idx].url, stations[idx].name);
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/stop") {
    stream_->stop();
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && (path == "/api/next" || path == "/api/prev")) {
    const auto &stations = storage_->getStations();
    if (stations.empty()) {
      sendText(fd, 400, "text/plain", "Brak stacji");
      return;
    }
    int n = (int)stations.size();
    int delta = (path == "/api/next") ? 1 : -1;
    int idx = (storage_->getStationIndex() + delta + n) % n;
    storage_->saveStationIndex(idx);
    stream_->play(stations[idx].url, stations[idx].name);
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/volume") {
    std::string val = getFormParam(body, "value");
    if (val.empty()) {
      sendText(fd, 400, "text/plain", "Brak parametru value");
      return;
    }
    int v = atoi(val.c_str());
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    bt_->setVolume((uint8_t)v);
    storage_->saveVolume((uint8_t)v);
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/mute") {
    std::string m = getFormParam(body, "muted");
    bt_->setMuted(m.empty() ? !bt_->isMuted() : (m == "1"));
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/testtone") {
    std::string on = getFormParam(body, "on");
    bool enable = on.empty() ? !bt_->isTestTone() : (on == "1");
    bt_->setTestTone(enable);
    sendText(fd, 200, "text/plain", enable ? "TONE_ON" : "TONE_OFF");
  } else if (method == "POST" && path == "/api/stations/add") {
    if (!storage_->addStation(getFormParam(body, "name"),
                              getFormParam(body, "url"))) {
      sendText(fd, 400, "text/plain", "Nieprawidlowa stacja (wymagane http://)");
      return;
    }
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/stations/delete") {
    std::string idxStr = getFormParam(body, "index");
    if (idxStr.empty() || !storage_->removeStation(atoi(idxStr.c_str()))) {
      sendText(fd, 400, "text/plain", "Nie mozna usunac stacji");
      return;
    }
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/stations/reset") {
    storage_->resetDefaultStations();
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/bt/scan") {
    stream_->stop();
    bool ok = bt_->startScan();
    sendText(fd, ok ? 200 : 500, "text/plain", ok ? "OK" : "Blad skanowania BT");
  } else if (method == "POST" && path == "/api/bt/connect") {
    stream_->stop();
    std::string mac = getFormParam(body, "mac");
    std::string name = getFormParam(body, "name");
    strTrimInPlace(mac);
    strTrimInPlace(name);
    bool ok = false;
    if (!mac.empty()) {
      ok = bt_->connectByMac(mac, name);
      if (ok) storage_->saveBtTarget(name.empty() ? mac : name, mac);
    } else if (!name.empty()) {
      ok = bt_->connectByName(name);
      if (ok) storage_->saveBtTarget(name, "");
    } else {
      sendText(fd, 400, "text/plain", "Podaj nazwe lub MAC");
      return;
    }
    sendText(fd, ok ? 200 : 500, "text/plain", ok ? "OK" : "Blad laczenia BT");
  } else if (method == "POST" && path == "/api/bt/disconnect") {
    bt_->disconnect();
    sendText(fd, 200, "text/plain", "OK");
  } else if (method == "POST" && path == "/api/wifi") {
    std::string ssid = getFormParam(body, "ssid");
    std::string pass = getFormParam(body, "pass");
    strTrimInPlace(ssid);
    if (ssid.empty()) {
      sendText(fd, 400, "text/plain", "Podaj SSID");
      return;
    }
    storage_->saveWifi(ssid, pass);
    sendText(fd, 200, "text/plain", "Zapisano. Restartowanie ESP32...");
    closePending();
    idfDelayMs(500);
    esp_restart();
  } else {
    sendText(fd, 404, "text/plain", "Not Found");
  }
}
