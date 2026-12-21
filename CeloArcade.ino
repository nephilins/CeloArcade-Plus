#include <Arduino.h>
#include <WiFi.h>
#include <Preferences.h>
#include <ESPmDNS.h>
#include <LittleFS.h>
#include <SD.h>
#include <ff.h>
#include <SPI.h>
#include <esp_http_server.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <unistd.h>
#include "web_assets.h"

// Auto-detect onboard LED and BOOT button across the ESP32 family (4MB+ Flash)
#if defined(CONFIG_IDF_TARGET_ESP32C3)
  static constexpr int  PIN_LED  = 8;     // ESP32-C3 SuperMini onboard LED (active LOW)
  static constexpr int  PIN_BOOT = 9;     // ESP32-C3 BOOT button (active LOW)
  static constexpr bool LED_ACTIVE_LOW = true;
#elif defined(CONFIG_IDF_TARGET_ESP32C6)
  static constexpr int  PIN_LED  = 15;    // ESP32-C6 SuperMini onboard LED
  static constexpr int  PIN_BOOT = 9;     // ESP32-C6 BOOT button (active LOW)
  static constexpr bool LED_ACTIVE_LOW = false;
#elif defined(CONFIG_IDF_TARGET_ESP32S2)
  static constexpr int  PIN_LED  = 15;    // ESP32-S2 Mini onboard LED
  static constexpr int  PIN_BOOT = 0;     // ESP32-S2 BOOT button (active LOW)
  static constexpr bool LED_ACTIVE_LOW = false;
#elif defined(CONFIG_IDF_TARGET_ESP32S3)
  #ifdef LED_BUILTIN
    static constexpr int PIN_LED = LED_BUILTIN;
  #else
    static constexpr int PIN_LED = 48;    // ESP32-S3 SuperMini / DevKit LED
  #endif
  static constexpr int  PIN_BOOT = 0;     // ESP32-S3 BOOT button (active LOW)
  static constexpr bool LED_ACTIVE_LOW = false;
#else
  // Classic ESP32 (WROOM / DevKit / D1 Mini)
  static constexpr int  PIN_LED  = 2;     // Classic ESP32 onboard LED
  static constexpr int  PIN_BOOT = 0;     // Classic ESP32 BOOT button (active LOW)
  static constexpr bool LED_ACTIVE_LOW = false;
#endif

// microSD via SPI (VSPI) — apenas ESP32 clássico nesta fase (ver design.md D1)
// VSPI padrao da variante esp32: SCK=18, MOSI=23, MISO=19; CS configurado abaixo.
#if defined(CONFIG_IDF_TARGET_ESP32)
  static constexpr int  SD_CS_PIN = 5;
  static constexpr bool HAS_SD_SLOT = true;
#else
  static constexpr bool HAS_SD_SLOT = false;
#endif
static bool sd_ready = false;
static const char* store_backend();  // definicao junto aos helpers de armazenamento (antes de /api/info)

static inline void set_led(bool on) {
  digitalWrite(PIN_LED, (on ^ LED_ACTIVE_LOW) ? HIGH : LOW);
}
static constexpr int MAX_STATIONS = 2;
static constexpr int MAX_PADS_PER_STATION = 2;
static constexpr const char* DEFAULT_STATIC_IP = "192.168.1.200";

Preferences prefs;
httpd_handle_t server = nullptr;

// Independent play stations: each station owns one screen (TV fd) and up to
// two phone pads (local P1/P2), plus its own pad layout mode. All routing in
// ws_handler goes through this table via the sender fd. Guarded by
// stations_lock (held only around lookup/allocation/cleanup, never sends).
struct Station {
  int tv_fd = -1;
  int pad_fds[MAX_PADS_PER_STATION] = {-1, -1};
  String pad_mode = "MODE:ARCADE";
};
static Station stations[MAX_STATIONS];
// Screens that registered while both stations were taken (T:0). The oldest
// waiting screen is promoted automatically when a station frees up.
static constexpr int MAX_WAITING_TVS = 6;
static int waiting_tv_fds[MAX_WAITING_TVS] = {-1, -1, -1, -1, -1, -1};
static SemaphoreHandle_t stations_lock = nullptr;

struct StationsLock {
  StationsLock() { if (stations_lock) xSemaphoreTake(stations_lock, portMAX_DELAY); }
  ~StationsLock() { if (stations_lock) xSemaphoreGive(stations_lock); }
};

static bool ap_mode = false;
static bool wifi_configured = false;
static String active_ssid = "";
static String active_ip = "";
static String saved_static_ip = DEFAULT_STATIC_IP;
static uint32_t boot_hold_start = 0;
static bool restart_pending = false;
static uint32_t restart_at_ms = 0;
static String active_lang = "LANG:pt";
static bool fs_ready = false;

struct WsAsyncMsg {
  int fd;
  size_t len;
  char* data;
};

static void ws_async_worker(void* arg) {
  WsAsyncMsg* msg = static_cast<WsAsyncMsg*>(arg);
  if (server && msg->fd >= 0 && msg->data) {
    httpd_ws_frame_t pkt = {};
    pkt.type = HTTPD_WS_TYPE_TEXT;
    pkt.payload = reinterpret_cast<uint8_t*>(msg->data);
    pkt.len = msg->len;
    httpd_ws_send_frame_async(server, msg->fd, &pkt);
  }
  if (msg->data) free(msg->data);
  free(msg);
}

static void ws_send_text_len(int fd, const char* text, size_t len) {
  if (!server || fd < 0 || !text || len == 0) return;
  if (len > 4096) len = 4096;
  WsAsyncMsg* msg = static_cast<WsAsyncMsg*>(malloc(sizeof(WsAsyncMsg)));
  if (!msg) return;
  msg->data = static_cast<char*>(malloc(len + 1));
  if (!msg->data) {
    free(msg);
    return;
  }
  msg->fd = fd;
  msg->len = len;
  memcpy(msg->data, text, len);
  msg->data[len] = '\0';
  if (httpd_queue_work(server, ws_async_worker, msg) != ESP_OK) {
    free(msg->data);
    free(msg);
  }
}

static void ws_send_text(int fd, const char* text) {
  if (!text) return;
  ws_send_text_len(fd, text, strlen(text));
}

// --- Station helpers (callers hold StationsLock unless noted) ---

static int station_of_tv_locked(int fd) {
  for (int s = 0; s < MAX_STATIONS; s++) {
    if (stations[s].tv_fd == fd) return s;
  }
  return -1;
}

// Finds a pad fd in the table; on hit returns true and sets station/slot (0-based).
static bool pad_assignment_locked(int fd, int& station, int& slot) {
  for (int s = 0; s < MAX_STATIONS; s++) {
    for (int p = 0; p < MAX_PADS_PER_STATION; p++) {
      if (stations[s].pad_fds[p] == fd) { station = s; slot = p; return true; }
    }
  }
  return false;
}

// Sends the station-scoped P1/P2 presence frame to that station's TV only.
static void send_station_players(int station) {
  if (station < 0 || station >= MAX_STATIONS) return;
  int tv_fd;
  char buf[16];
  {
    StationsLock lock;
    tv_fd = stations[station].tv_fd;
    snprintf(buf, sizeof(buf), "P:%d:%d",
             stations[station].pad_fds[0] >= 0 ? 1 : 0,
             stations[station].pad_fds[1] >= 0 ? 1 : 0);
  }
  if (tv_fd >= 0) ws_send_text(tv_fd, buf);
}

static void broadcast_roms_changed() {
  int tv_fds[MAX_STATIONS];
  {
    StationsLock lock;
    for (int s = 0; s < MAX_STATIONS; s++) tv_fds[s] = stations[s].tv_fd;
  }
  for (int s = 0; s < MAX_STATIONS; s++) {
    if (tv_fds[s] >= 0) ws_send_text(tv_fds[s], "ROMS:CHANGED");
  }
}

static int waiting_tv_index_locked(int fd) {
  for (int i = 0; i < MAX_WAITING_TVS; i++) {
    if (waiting_tv_fds[i] == fd) return i;
  }
  return -1;
}

// Assigns the lowest free station to a TV fd (idempotent per fd).
// Returns the 0-based station index, or -1 when both stations are taken
// (the fd is then queued as waiting and promoted when a station frees).
static int register_tv_station(int fd) {
  StationsLock lock;
  int existing = station_of_tv_locked(fd);
  if (existing >= 0) return existing;
  int wi = waiting_tv_index_locked(fd);
  for (int s = 0; s < MAX_STATIONS; s++) {
    if (stations[s].tv_fd < 0) {
      if (wi >= 0) waiting_tv_fds[wi] = -1;
      stations[s].tv_fd = fd;
      return s;
    }
  }
  if (wi < 0) {
    for (int i = 0; i < MAX_WAITING_TVS; i++) {
      if (waiting_tv_fds[i] < 0) { waiting_tv_fds[i] = fd; break; }
    }
  }
  return -1;
}

// Pairs a pad fd. requested_station is 0-based, or -1 for FIFO (first free
// local slot scanning stations in order). Stations without a screen are
// skipped. Idempotent per fd. On return, station/slot are 0-based, or
// slot = -1 for spectator (station echoes the request when given, else -1).
// pad_mode_out receives the paired station's layout mode (default when unpaired).
static void register_pad_station(int fd, int requested_station,
                                 int& station, int& slot, String& pad_mode_out) {
  StationsLock lock;
  if (pad_assignment_locked(fd, station, slot)) {
    pad_mode_out = stations[station].pad_mode;
    return;
  }
  station = requested_station;
  slot = -1;
  pad_mode_out = "MODE:ARCADE";
  for (int k = 0; k < MAX_STATIONS; k++) {
    int s = (requested_station >= 0) ? requested_station : k;
    if (s < 0 || s >= MAX_STATIONS) break;
    if (stations[s].tv_fd < 0) {
      if (requested_station >= 0) break;
      continue;
    }
    for (int p = 0; p < MAX_PADS_PER_STATION; p++) {
      if (stations[s].pad_fds[p] < 0) {
        stations[s].pad_fds[p] = fd;
        station = s;
        slot = p;
        pad_mode_out = stations[s].pad_mode;
        return;
      }
    }
    if (requested_station >= 0) break;
  }
}

static void on_socket_close(httpd_handle_t hd, int sockfd) {
  (void)hd;
  int pad_station = -1;
  int released_pads[MAX_PADS_PER_STATION] = {-1, -1};
  int promoted_fd = -1, promoted_station = -1;
  {
    StationsLock lock;
    int slot = -1;
    if (pad_assignment_locked(sockfd, pad_station, slot)) {
      stations[pad_station].pad_fds[slot] = -1;
    } else {
      pad_station = -1;
    }
    int wi = waiting_tv_index_locked(sockfd);
    if (wi >= 0) waiting_tv_fds[wi] = -1;
    int tv_station = station_of_tv_locked(sockfd);
    if (tv_station >= 0) {
      for (int p = 0; p < MAX_PADS_PER_STATION; p++) {
        released_pads[p] = stations[tv_station].pad_fds[p];
        stations[tv_station].pad_fds[p] = -1;
      }
      stations[tv_station].tv_fd = -1;
      stations[tv_station].pad_mode = "MODE:ARCADE";
      // Promote the oldest waiting screen into the freed station.
      for (int i = 0; i < MAX_WAITING_TVS && promoted_fd < 0; i++) {
        if (waiting_tv_fds[i] >= 0) {
          promoted_fd = waiting_tv_fds[i];
          waiting_tv_fds[i] = -1;
          stations[tv_station].tv_fd = promoted_fd;
          promoted_station = tv_station;
        }
      }
    }
  }
  close(sockfd);
  for (int p = 0; p < MAX_PADS_PER_STATION; p++) {
    if (released_pads[p] >= 0) ws_send_text(released_pads[p], "S:0:0");
  }
  if (pad_station >= 0) send_station_players(pad_station);
  if (promoted_fd >= 0) {
    char msg[16];
    snprintf(msg, sizeof(msg), "T:%d", promoted_station + 1);
    ws_send_text(promoted_fd, msg);
    send_station_players(promoted_station);
  }
}

static esp_err_t serve_gz_html(httpd_req_t* req, const uint8_t* data, uint32_t len) {
  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char*>(data), len);
}

static esp_err_t tv_get_handler(httpd_req_t* req) {
  return serve_gz_html(req, TV_HTML_GZ, TV_HTML_GZ_LEN);
}

static esp_err_t pad_get_handler(httpd_req_t* req) {
  return serve_gz_html(req, PAD_HTML_GZ, PAD_HTML_GZ_LEN);
}

static esp_err_t wifi_get_handler(httpd_req_t* req) {
  return serve_gz_html(req, WIFI_HTML_GZ, WIFI_HTML_GZ_LEN);
}

static esp_err_t snes_js_get_handler(httpd_req_t* req) {
  httpd_resp_set_type(req, "application/javascript; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=86400");
  return httpd_resp_send(req, reinterpret_cast<const char*>(SNES_JS_GZ), SNES_JS_GZ_LEN);
}

static esp_err_t nes_js_get_handler(httpd_req_t* req) {
  httpd_resp_set_type(req, "application/javascript; charset=utf-8");
  httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "public, max-age=86400");
  return httpd_resp_send(req, reinterpret_cast<const char*>(NES_JS_GZ), NES_JS_GZ_LEN);
}

static String url_decode(const String& s) {
  String out;
  out.reserve(s.length());
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '+') {
      out += ' ';
    } else if (c == '%' && i + 2 < s.length()) {
      char hex[3] = { s[i + 1], s[i + 2], 0 };
      out += static_cast<char>(strtol(hex, nullptr, 16));
      i += 2;
    } else {
      out += c;
    }
  }
  return out;
}

static String form_field(const String& body, const char* key) {
  String pat = String(key) + "=";
  int idx = -1;
  if (body.startsWith(pat)) idx = 0;
  else {
    int f = body.indexOf("&" + pat);
    if (f >= 0) idx = f + 1;
  }
  if (idx < 0) return "";
  int start = idx + pat.length();
  int end = body.indexOf('&', start);
  String raw = (end < 0) ? body.substring(start) : body.substring(start, end);
  return url_decode(raw);
}

static String json_escape(const String& s) {
  String out;
  out.reserve(s.length() + 4);
  for (size_t i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (static_cast<uint8_t>(c) >= 0x20) out += c;
  }
  return out;
}

static esp_err_t scan_get_handler(httpd_req_t* req) {
  int n = WiFi.scanNetworks(false, false);
  struct Net { String ssid; int32_t rssi; bool open; };
  Net nets[12];
  int count = 0;

  for (int i = 0; i < n; i++) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    int32_t r = WiFi.RSSI(i);
    bool op = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);

    int dup = -1;
    for (int k = 0; k < count; k++) {
      if (nets[k].ssid == s) { dup = k; break; }
    }
    if (dup >= 0) {
      if (r > nets[dup].rssi) { nets[dup].rssi = r; nets[dup].open = op; }
    } else if (count < 12) {
      nets[count++] = { s, r, op };
    }
  }
  WiFi.scanDelete();

  for (int i = 0; i < count - 1; i++) {
    for (int j = i + 1; j < count; j++) {
      if (nets[j].rssi > nets[i].rssi) {
        Net tmp = nets[i];
        nets[i] = nets[j];
        nets[j] = tmp;
      }
    }
  }

  String json = "[";
  for (int i = 0; i < count; i++) {
    if (i > 0) json += ",";
    json += "{\"ssid\":\"" + json_escape(nets[i].ssid) + "\",\"rssi\":" + String(nets[i].rssi) + ",\"open\":" + (nets[i].open ? "true" : "false") + "}";
  }
  json += "]";

  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, json.c_str(), json.length());
}

static esp_err_t wifi_post_handler(httpd_req_t* req) {
  char buf[384];
  int total = req->content_len;
  if (total < 0 || total >= static_cast<int>(sizeof(buf))) total = sizeof(buf) - 1;
  int rec = 0;
  while (rec < total) {
    int r = httpd_req_recv(req, buf + rec, total - rec);
    if (r <= 0) break;
    rec += r;
  }
  buf[rec] = '\0';
  String body(buf);
  String ssid = form_field(body, "ssid");
  String pass = form_field(body, "pass");
  String ip = form_field(body, "ip");
  ip.trim();

  prefs.begin("arcade_wifi", false);
  prefs.putString("ssid", ssid);
  prefs.putString("pass", pass);
  prefs.putString("ip", ip);
  prefs.end();

  String target = (ssid.length() == 0)
    ? "http://192.168.4.1/"
    : (ip.length() > 0 ? ("http://" + ip + "/") : "http://celoarcade.local/");

  String html = "<!DOCTYPE html><html><meta charset='utf-8'><meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<body style='margin:0;background:#6de89c;color:#1b2236;font-family:Courier New,monospace;display:grid;place-items:center;height:100vh;text-align:center;padding:16px'>"
    "<div style='background:#d9e4f0;border:4px solid #1b2236;padding:22px;max-width:420px;box-shadow:0 8px 0 #1b2236'>"
    "<h2 style='margin-top:0'>SALVO! REINICIANDO...</h2>"
    "<p><b>Aguarde 5 segundos</b> e abra no navegador da TV ou PC:</p>"
    "<p style='background:#1b2236;color:#ffd447;padding:10px;font-weight:bold;font-size:18px'>" + target + "</p>"
    "<p style='font-size:12px'>Tambem disponivel em <b>http://celoarcade.local/</b></p>"
    "</div></body></html>";

  httpd_resp_set_type(req, "text/html; charset=utf-8");
  httpd_resp_send(req, html.c_str(), html.length());

  restart_pending = true;
  restart_at_ms = millis() + 900;
  return ESP_OK;
}

static esp_err_t info_get_handler(httpd_req_t* req) {
  bool any_p1 = false, any_p2 = false;
  {
    StationsLock lock;
    for (int s = 0; s < MAX_STATIONS; s++) {
      if (stations[s].pad_fds[0] >= 0) any_p1 = true;
      if (stations[s].pad_fds[1] >= 0) any_p2 = true;
    }
  }
  char json[340];
  snprintf(json, sizeof(json),
           "{\"mode\":\"%s\",\"first_run\":%s,\"ssid\":\"%s\",\"ip\":\"%s\",\"static_ip\":\"%s\",\"p1\":%s,\"p2\":%s,\"backend\":\"%s\"}",
           ap_mode ? "AP" : "STA",
           wifi_configured ? "false" : "true",
           json_escape(active_ssid).c_str(),
           active_ip.c_str(),
           saved_static_ip.c_str(),
           any_p1 ? "true" : "false",
           any_p2 ? "true" : "false",
           store_backend());
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, json, strlen(json));
}

static esp_err_t ws_handler(httpd_req_t* req) {
  if (req->method == HTTP_GET) {
    return ESP_OK;
  }

  httpd_ws_frame_t pkt = {};
  pkt.type = HTTPD_WS_TYPE_TEXT;
  esp_err_t ret = httpd_ws_recv_frame(req, &pkt, 0);
  if (ret != ESP_OK) return ret;
  if (pkt.len == 0) return ESP_OK;

  char stack_buf[96];
  char* buf = stack_buf;
  bool heap_buf = false;
  if (pkt.len >= sizeof(stack_buf)) {
    if (pkt.len > 4096) {
      uint8_t* tmp = static_cast<uint8_t*>(malloc(pkt.len + 1));
      if (!tmp) return ESP_ERR_NO_MEM;
      pkt.payload = tmp;
      ret = httpd_ws_recv_frame(req, &pkt, pkt.len);
      free(tmp);
      return ret;
    }
    buf = static_cast<char*>(malloc(pkt.len + 1));
    if (!buf) return ESP_ERR_NO_MEM;
    heap_buf = true;
  }

  pkt.payload = reinterpret_cast<uint8_t*>(buf);
  ret = httpd_ws_recv_frame(req, &pkt, pkt.len);
  if (ret != ESP_OK) {
    if (heap_buf) free(buf);
    return ret;
  }
  buf[pkt.len] = '\0';

  int fd = httpd_req_to_sockfd(req);

  if (strcmp(buf, "R:TV") == 0) {
    int station = register_tv_station(fd);
    char msg[16];
    snprintf(msg, sizeof(msg), "T:%d", station >= 0 ? station + 1 : 0);
    httpd_ws_frame_t out = {};
    out.type = HTTPD_WS_TYPE_TEXT;
    out.payload = reinterpret_cast<uint8_t*>(msg);
    out.len = strlen(msg);
    httpd_ws_send_frame(req, &out);
    if (station >= 0) send_station_players(station);
  } else if (strcmp(buf, "R:PAD") == 0 || strncmp(buf, "R:PAD:", 6) == 0) {
    // Optional requested station: R:PAD:<1-based station> (from the screen's QR).
    int requested = -1;
    bool request_valid = true;
    if (buf[5] == ':') {
      int n = atoi(buf + 6);
      if (n >= 1 && n <= MAX_STATIONS) requested = n - 1;
      else request_valid = false;
    }
    int station = requested, slot = -1;
    String pad_mode = "MODE:ARCADE";
    String lang;
    if (request_valid) register_pad_station(fd, requested, station, slot, pad_mode);
    {
      StationsLock lock;
      lang = active_lang;
    }
    char reply[16];
    snprintf(reply, sizeof(reply), "S:%d:%d", slot >= 0 ? slot + 1 : 0,
             station >= 0 ? station + 1 : 0);
    httpd_ws_frame_t out = {};
    out.type = HTTPD_WS_TYPE_TEXT;
    out.payload = reinterpret_cast<uint8_t*>(reply);
    out.len = strlen(reply);
    httpd_ws_send_frame(req, &out);
    ws_send_text(fd, pad_mode.c_str());
    ws_send_text(fd, lang.c_str());
    if (slot >= 0) send_station_players(station);
  } else if (buf[0] == 'B' && buf[1] == ':') {
    // Pad inputs: only to the sender station's TV, local slot rewritten.
    const char* colon = strchr(buf + 2, ':');
    if (colon) {
      int station = -1, slot = -1, tv_fd = -1;
      {
        StationsLock lock;
        if (pad_assignment_locked(fd, station, slot)) tv_fd = stations[station].tv_fd;
      }
      if (tv_fd >= 0) {
        char out[40];
        snprintf(out, sizeof(out), "B:%d:%s", slot + 1, colon + 1);
        ws_send_text_len(tv_fd, out, strlen(out));
      }
    }
  } else if (strncmp(buf, "CMD:", 4) == 0) {
    // Commands from Phone (e.g. CMD:HOME): only its own station's TV.
    int station = -1, slot = -1, tv_fd = -1;
    {
      StationsLock lock;
      if (pad_assignment_locked(fd, station, slot)) tv_fd = stations[station].tv_fd;
    }
    if (tv_fd >= 0) ws_send_text_len(tv_fd, buf, pkt.len);
  } else if (buf[0] == 'M' && buf[1] == ':') {
    // ROM upload relay: Phone -> its station's TV only.
    int station = -1, slot = -1, tv_fd = -1;
    {
      StationsLock lock;
      if (pad_assignment_locked(fd, station, slot)) tv_fd = stations[station].tv_fd;
    }
    if (tv_fd >= 0) ws_send_text_len(tv_fd, buf, pkt.len);
  } else if (buf[0] == 'A' && buf[1] == ':') {
    // ROM upload ACK: TV -> its station's pads only.
    int station = -1;
    int pad_fds[MAX_PADS_PER_STATION] = {-1, -1};
    {
      StationsLock lock;
      station = station_of_tv_locked(fd);
      if (station >= 0) {
        for (int p = 0; p < MAX_PADS_PER_STATION; p++) pad_fds[p] = stations[station].pad_fds[p];
      }
    }
    for (int p = 0; p < MAX_PADS_PER_STATION; p++) {
      if (pad_fds[p] >= 0) ws_send_text_len(pad_fds[p], buf, pkt.len);
    }
  } else if (strncmp(buf, "MODE:", 5) == 0) {
    // Controller layout mode (MODE:ARCADE / MODE:SNES), per station.
    int pad_fds[MAX_PADS_PER_STATION] = {-1, -1};
    {
      StationsLock lock;
      int station = station_of_tv_locked(fd);
      if (station >= 0) {
        stations[station].pad_mode = String(buf);
        for (int p = 0; p < MAX_PADS_PER_STATION; p++) pad_fds[p] = stations[station].pad_fds[p];
      }
    }
    for (int p = 0; p < MAX_PADS_PER_STATION; p++) {
      if (pad_fds[p] >= 0) ws_send_text_len(pad_fds[p], buf, pkt.len);
    }
  } else if (strncmp(buf, "LANG:", 5) == 0) {
    // Sync language (LANG:pt / LANG:en) across all TVs and Phones (global).
    int targets[MAX_STATIONS * (1 + MAX_PADS_PER_STATION)];
    int n_targets = 0;
    {
      StationsLock lock;
      active_lang = String(buf);
      for (int s = 0; s < MAX_STATIONS; s++) {
        if (stations[s].tv_fd >= 0) targets[n_targets++] = stations[s].tv_fd;
        for (int p = 0; p < MAX_PADS_PER_STATION; p++) {
          if (stations[s].pad_fds[p] >= 0) targets[n_targets++] = stations[s].pad_fds[p];
        }
      }
    }
    for (int i = 0; i < n_targets; i++) ws_send_text_len(targets[i], buf, pkt.len);
  } else if (buf[0] == 'V' && buf[1] == ':') {
    int player = atoi(buf + 2);
    const char* colon = strchr(buf + 2, ':');
    if (colon) {
      char vmsg[16];
      snprintf(vmsg, sizeof(vmsg), "V:%s", colon + 1);
      int pad_fds[MAX_PADS_PER_STATION] = {-1, -1};
      {
        StationsLock lock;
        int station = station_of_tv_locked(fd);
        if (station >= 0) {
          for (int p = 0; p < MAX_PADS_PER_STATION; p++) pad_fds[p] = stations[station].pad_fds[p];
        }
      }
      if (player == 1 || player == 0) { if (pad_fds[0] >= 0) ws_send_text(pad_fds[0], vmsg); }
      if (player == 2 || player == 0) { if (pad_fds[1] >= 0) ws_send_text(pad_fds[1], vmsg); }
    }
  }
  if (heap_buf) free(buf);
  return ESP_OK;
}

static String query_param(httpd_req_t* req, const char* key) {
  size_t qlen = httpd_req_get_url_query_len(req);
  if (qlen == 0 || qlen > 384) return "";
  char qbuf[386];
  if (httpd_req_get_url_query_str(req, qbuf, sizeof(qbuf)) != ESP_OK) return "";
  return form_field(String(qbuf), key);
}

static String sanitize_rom_name(const String& raw) {
  String s = raw;
  int slash = s.lastIndexOf('/');
  if (slash >= 0) s = s.substring(slash + 1);
  int bslash = s.lastIndexOf('\\');
  if (bslash >= 0) s = s.substring(bslash + 1);
  s.trim();
  if (s.endsWith(".gz") || s.endsWith(".GZ")) s = s.substring(0, s.length() - 3);

  int dot = s.lastIndexOf('.');
  if (dot <= 0) return "";
  String base = s.substring(0, dot);
  String ext = s.substring(dot);
  ext.toLowerCase();
  if (ext != ".nes" && ext != ".sfc" && ext != ".smc") return "";

  String clean;
  clean.reserve(256);
  for (size_t i = 0; i < base.length() && clean.length() < 240; i++) {  // ate o limite LFN (255) menos extensao/.gz/.srm
    char c = base[i];
    if (static_cast<uint8_t>(c) < 0x20 || static_cast<uint8_t>(c) > 0x7E) continue;
    if (c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
      clean += '_';
    } else {
      clean += c;
    }
  }
  clean.trim();
  if (clean.length() == 0) clean = "game";
  return clean + ext;
}

// ===== Armazenamento: microSD (preferencial) ou LittleFS (fallback) =====
static String fmt_u64(uint64_t v) {
  char buf[24];
  snprintf(buf, sizeof(buf), "%llu", static_cast<unsigned long long>(v));
  return String(buf);
}

static bool store_ready() { return sd_ready || fs_ready; }
static const char* store_backend() { return sd_ready ? "sd" : "littlefs"; }
static fs::FS* active_fs() { return sd_ready ? static_cast<fs::FS*>(&SD) : static_cast<fs::FS*>(&LittleFS); }
static String roms_dir() { return sd_ready ? "/roms" : "/r"; }
static String saves_dir() { return "/saves"; }
static String save_path_for(const String& romName) { return saves_dir() + "/" + romName + ".srm"; }
// Base da SRAM no heap do emulador (descoberta em runtime, cacheada por ROM no cartao)
static String sram_base_path(const String& romName) {
  String key = romName;
  int dot = key.lastIndexOf('.');
  if (dot > 0) key = key.substring(0, dot);
  String out;
  for (size_t i = 0; i < key.length() && out.length() < 200; i++) {
    char c = key[i];
    bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
    out += ok ? c : '_';
  }
  if (out.length() == 0) out = "game";
  return saves_dir() + "/.celo-base-" + out + ".txt";
}
static uint64_t store_total() { return sd_ready ? SD.totalBytes() : static_cast<uint64_t>(LittleFS.totalBytes()); }
static uint64_t store_used() { return sd_ready ? SD.usedBytes() : static_cast<uint64_t>(LittleFS.usedBytes()); }
// Cache de total/used do SD: SD.usedBytes() varre a FAT inteira (~2s num cartao de 2GB)
// a cada listagem. TTL curto + invalidacao em upload/delete (ver handlers).
static uint64_t sd_total_cached = 0, sd_used_cached = 0;
static unsigned long sd_cache_at_ms = 0;
static void store_stats_cached(uint64_t& total, uint64_t& used) {
  unsigned long now = millis();
  if (sd_ready && sd_cache_at_ms != 0 && (now - sd_cache_at_ms) < 30000) {
    total = sd_total_cached; used = sd_used_cached; return;
  }
  total = store_total(); used = store_used();
  if (sd_ready) { sd_total_cached = total; sd_used_cached = used; sd_cache_at_ms = now; }
}
static void store_stats_invalidate() { sd_cache_at_ms = 0; }

static bool try_mount_sd() {
#if defined(CONFIG_IDF_TARGET_ESP32)
  if (sd_ready) return true;
  if (!HAS_SD_SLOT) return false;
  if (!SD.begin(static_cast<uint8_t>(SD_CS_PIN), SPI, 8000000, "/sd", 5, false)) {
    Serial.println("[SD] microSD nao montado (sem cartao ou nao-FAT); usando LittleFS");
    return false;
  }
  sd_ready = true;
  if (!SD.exists("/roms")) SD.mkdir("/roms");
  if (!SD.exists("/saves")) SD.mkdir("/saves");
  Serial.printf("[SD] microSD montado: %s / %s bytes\n",
                fmt_u64(SD.usedBytes()).c_str(), fmt_u64(SD.totalBytes()).c_str());
  return true;
#else
  return false;
#endif
}

static esp_err_t roms_list_get_handler(httpd_req_t* req) {
  if (!sd_ready) try_mount_sd();  // retry 1x por listagem (cartao inserido apos o boot)
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  uint64_t total, used;
  store_stats_cached(total, used);
  uint64_t free_b = (total > used) ? (total - used) : 0;

  if (sd_ready) {
    // Fast path (SD): FatFs direto em passada sequencial (nome+tipo+tamanho por
    // entrada, sem stat/fopen por arquivo) com resposta em streaming.
    // O caminho File/openNextFile faz stat()+fopen() por entrada (vfs_api), o que
    // leva ~1-2s por arquivo num diretorio FAT grande (~2000 entradas = travamento).
    FF_DIR fd;
    if (f_opendir(&fd, "0:/roms") == FR_OK) {
      httpd_resp_set_type(req, "application/json");
      httpd_resp_set_hdr(req, "Cache-Control", "no-store");
      esp_err_t err = ESP_OK;
      String out = "{\"backend\":\"" + String(store_backend()) + "\",\"total\":" + fmt_u64(total) + ",\"used\":" + fmt_u64(used) + ",\"free\":" + fmt_u64(free_b) + ",\"roms\":[";
      FILINFO fno;
      bool first = true;
      while (err == ESP_OK && f_readdir(&fd, &fno) == FR_OK && fno.fname[0]) {
        if (fno.fattrib & AM_DIR) continue;
        String fname = String(fno.fname);
        if (fname.startsWith("._")) continue;  // AppleDouble criado ao copiar pelo macOS
        bool isGz = fname.endsWith(".gz");
        String disp = isGz ? fname.substring(0, fname.length() - 3) : fname;
        String lower = disp;
        lower.toLowerCase();
        if (!(lower.endsWith(".nes") || lower.endsWith(".sfc") || lower.endsWith(".smc"))) continue;
        out += String(first ? "" : ",") + "{\"name\":\"" + json_escape(disp) + "\",\"size\":" + String((uint64_t)fno.fsize) + ",\"gz\":" + (isGz ? "true" : "false") + "}";
        first = false;
        if (out.length() >= 4096) {  // lotes grandes: menos chunks TCP, listagem muito mais rapida
          err = httpd_resp_send_chunk(req, out.c_str(), (ssize_t)out.length());
          out = "";
        }
      }
      f_closedir(&fd);
      if (err == ESP_OK) {
        out += "]}";
        err = httpd_resp_send_chunk(req, out.c_str(), (ssize_t)out.length());
      }
      if (err == ESP_OK) err = httpd_resp_send_chunk(req, NULL, 0);  // termina o chunked (obrigatorio no esp_http_server)
      return err;
    }
    // f_opendir falhou: cai para o caminho legado abaixo
  }

  String json = "{\"backend\":\"" + String(store_backend()) + "\",\"total\":" + fmt_u64(total) + ",\"used\":" + fmt_u64(used) + ",\"free\":" + fmt_u64(free_b) + ",\"roms\":[";
  bool first = true;
  File dir = active_fs()->open(roms_dir());
  if (dir && dir.isDirectory()) {
    File f = dir.openNextFile();
    while (f) {
      if (!f.isDirectory()) {
        String fname = String(f.name());
        int sl = fname.lastIndexOf('/');
        if (sl >= 0) fname = fname.substring(sl + 1);
        bool isGz = fname.endsWith(".gz");
        String disp = isGz ? fname.substring(0, fname.length() - 3) : fname;
        String lower = disp;
        lower.toLowerCase();
        if (!fname.startsWith("._") && (lower.endsWith(".nes") || lower.endsWith(".sfc") || lower.endsWith(".smc"))) {  // ignora AppleDouble do macOS
          if (!first) json += ",";
          first = false;
          json += "{\"name\":\"" + json_escape(disp) + "\",\"size\":" + String(f.size()) + ",\"gz\":" + (isGz ? "true" : "false") + "}";
        }
      }
      f.close();
      f = dir.openNextFile();
    }
    dir.close();
  }
  json += "]}";

  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, json.c_str(), json.length());
}

static esp_err_t roms_upload_post_handler(httpd_req_t* req) {
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome de ROM invalido");
    return ESP_FAIL;
  }
  bool isGz = (query_param(req, "gz") == "1");
  int remaining = req->content_len;
  if (remaining <= 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Arquivo vazio");
    return ESP_FAIL;
  }

  String romDir = roms_dir();
  String pathRaw = romDir + "/" + name;
  String pathGz = pathRaw + ".gz";
  fs::FS* store = active_fs();
  if (store->exists(pathRaw)) store->remove(pathRaw);
  if (store->exists(pathGz)) store->remove(pathGz);

  uint64_t total = store_total();
  uint64_t used = store_used();
  uint64_t free_b = (total > used) ? (total - used) : 0;
  if (static_cast<uint64_t>(remaining) + 8192 > free_b) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Espaco insuficiente no ESP32");
    return ESP_FAIL;
  }

  String targetPath = isGz ? pathGz : pathRaw;
  File f = store->open(targetPath, FILE_WRITE);
  if (!f) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao criar arquivo");
    return ESP_FAIL;
  }

  uint8_t buf[2048];
  size_t written = 0;
  bool ok = true;
  while (remaining > 0) {
    int to_read = remaining > static_cast<int>(sizeof(buf)) ? static_cast<int>(sizeof(buf)) : remaining;
    int r = httpd_req_recv(req, reinterpret_cast<char*>(buf), to_read);
    if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (r <= 0) {
      ok = false;
      break;
    }
    if (f.write(buf, r) != static_cast<size_t>(r)) {
      ok = false;
      break;
    }
    written += r;
    remaining -= r;
  }
  f.close();

  if (!ok) {
    store->remove(targetPath);
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao gravar ROM no armazenamento");
    return ESP_FAIL;
  }

  Serial.printf("[ROM] Salva na Flash: %s (%u bytes)\n", targetPath.c_str(), static_cast<unsigned>(written));
  store_stats_invalidate();
  broadcast_roms_changed();

  String resp = "{\"ok\":true,\"name\":\"" + json_escape(name) + "\",\"size\":" + String(written)
    + ",\"used\":" + fmt_u64(store_used()) + ",\"total\":" + fmt_u64(store_total()) + "}";
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, resp.c_str(), resp.length());
}

static esp_err_t roms_file_get_handler(httpd_req_t* req) {
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome invalido");
    return ESP_FAIL;
  }
  String romDir = roms_dir();
  String pathGz = romDir + "/" + name + ".gz";
  String pathRaw = romDir + "/" + name;
  fs::FS* store = active_fs();
  bool isGz = false;
  File f;
  if (store->exists(pathGz)) {
    f = store->open(pathGz, FILE_READ);
    isGz = true;
  } else if (store->exists(pathRaw)) {
    f = store->open(pathRaw, FILE_READ);
  }
  if (!f) {
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "ROM nao encontrada");
    return ESP_FAIL;
  }

  httpd_resp_set_type(req, "application/octet-stream");
  if (isGz) httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");

  char buf[2048];
  esp_err_t err = ESP_OK;
  while (f.available()) {
    size_t n = f.read(reinterpret_cast<uint8_t*>(buf), sizeof(buf));
    if (n == 0) break;
    err = httpd_resp_send_chunk(req, buf, n);
    if (err != ESP_OK) break;
  }
  f.close();
  if (err == ESP_OK) {
    err = httpd_resp_send_chunk(req, nullptr, 0);
  }
  return err;
}

static esp_err_t roms_delete_post_handler(httpd_req_t* req) {
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome invalido");
    return ESP_FAIL;
  }
  String romDir = roms_dir();
  String pathRaw = romDir + "/" + name;
  String pathGz = pathRaw + ".gz";
  fs::FS* store = active_fs();
  bool removed = false;
  if (store->exists(pathGz)) removed = store->remove(pathGz) || removed;
  if (store->exists(pathRaw)) removed = store->remove(pathRaw) || removed;

  if (removed) {
    Serial.printf("[ROM] Deletada da Flash: %s\n", name.c_str());
    store_stats_invalidate();
    broadcast_roms_changed();
  }
  String resp = "{\"ok\":" + String(removed ? "true" : "false")
    + ",\"used\":" + fmt_u64(store_used()) + ",\"total\":" + fmt_u64(store_total()) + "}";
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, resp.c_str(), resp.length());
}

// ===== Battery saves (.srm) por ROM, no backend ativo =====
static constexpr int MAX_SAVE_BYTES = 512 * 1024;

static esp_err_t saves_get_handler(httpd_req_t* req) {
  if (!sd_ready) try_mount_sd();
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome invalido");
    return ESP_FAIL;
  }
  fs::FS* store = active_fs();
  String path = save_path_for(name);
  if (!store->exists(path)) {
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Save nao encontrado");
    return ESP_FAIL;
  }
  File f = store->open(path, FILE_READ);
  if (!f) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao ler save");
    return ESP_FAIL;
  }
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  esp_err_t err = ESP_OK;
  char buf[2048];
  while (f.available()) {
    size_t n = f.read(reinterpret_cast<uint8_t*>(buf), sizeof(buf));
    if (n == 0) break;
    err = httpd_resp_send_chunk(req, buf, n);
    if (err != ESP_OK) break;
  }
  f.close();
  if (err == ESP_OK) err = httpd_resp_send_chunk(req, nullptr, 0);
  return err;
}

// Serializa POSTs de save/base: dois POSTs concorrentes no mesmo .tmp causavam
// escrita intercalada e rename falho apos remover o save final (perda do save).
static SemaphoreHandle_t saves_mutex = nullptr;
struct SavesLock {
  bool taken = false;
  SavesLock() { if (saves_mutex && xSemaphoreTake(saves_mutex, portMAX_DELAY) == pdTRUE) taken = true; }
  ~SavesLock() { if (taken) xSemaphoreGive(saves_mutex); }
};

static esp_err_t saves_post_handler(httpd_req_t* req) {
  if (!sd_ready) try_mount_sd();
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome invalido");
    return ESP_FAIL;
  }
  SavesLock savesGuard;
  int remaining = req->content_len;
  if (remaining <= 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Save vazio");
    return ESP_FAIL;
  }
  if (remaining > MAX_SAVE_BYTES) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Save maior que 512 KiB");
    return ESP_FAIL;
  }

  fs::FS* store = active_fs();
  // (sem exists(saves_dir) por request: a pasta e criada na montagem do backend; cada operacao SD custa ~1s neste cartao)
  String finalPath = save_path_for(name);
  String tmpPath = finalPath + ".tmp";
  store->remove(tmpPath);  // no-op se ausente; evita um stat extra

  File f = store->open(tmpPath, FILE_WRITE);
  if (!f) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao criar save");
    return ESP_FAIL;
  }
  const size_t SAVE_CHUNK = 8192;  // lotes maiores: menos escritas/syncs na FAT (save de 128KB em ~10s -> alvo ~1-2s)
  uint8_t* buf = (uint8_t*)malloc(SAVE_CHUNK);
  if (!buf) {
    f.close();
    store->remove(tmpPath);
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Memoria insuficiente");
    return ESP_FAIL;
  }
  size_t written = 0;
  bool ok = true;
  while (remaining > 0) {
    int to_read = remaining > static_cast<int>(SAVE_CHUNK) ? static_cast<int>(SAVE_CHUNK) : remaining;
    int r = httpd_req_recv(req, reinterpret_cast<char*>(buf), to_read);
    if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (r <= 0) { ok = false; break; }
    if (f.write(buf, r) != static_cast<size_t>(r)) { ok = false; break; }
    written += r;
    remaining -= r;
  }
  f.close();
  free(buf);

  if (!ok) {
    // Sem remove() do .tmp aqui: o proximo POST de save do mesmo ROM o remove no
    // inicio, e o save valido anterior jamais e tocado (escrita atomica so no rename).
    // Evita um sync extra no cartao (~segundos) ao abortar um save na saida do jogo.
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao gravar save");
    return ESP_FAIL;
  }
  // Escrita atomica: o save valido anterior so e substituido apos o tmp completo.
  if (!store->rename(tmpPath, finalPath)) {
    store->remove(finalPath);
    if (!store->rename(tmpPath, finalPath)) {
      store->remove(tmpPath);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao finalizar save");
      return ESP_FAIL;
    }
  }
  Serial.printf("[SAVE] %s (%u bytes, backend=%s)\n", finalPath.c_str(),
                static_cast<unsigned>(written), store_backend());
  String resp = "{\"ok\":true,\"name\":\"" + json_escape(name) + "\",\"size\":" + String(written) + "}";
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, resp.c_str(), resp.length());
}

static esp_err_t saves_delete_post_handler(httpd_req_t* req) {
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome invalido");
    return ESP_FAIL;
  }
  fs::FS* store = active_fs();
  String path = save_path_for(name);
  bool removed = store->exists(path) && store->remove(path);
  String resp = "{\"ok\":" + String(removed ? "true" : "false") + "}";
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, resp.c_str(), resp.length());
}

static esp_err_t saves_base_get_handler(httpd_req_t* req) {
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome invalido");
    return ESP_FAIL;
  }
  fs::FS* store = active_fs();
  String path = sram_base_path(name);
  if (!store->exists(path)) {
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Base nao encontrada");
    return ESP_FAIL;
  }
  File f = store->open(path, FILE_READ);
  if (!f) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao ler base");
    return ESP_FAIL;
  }
  char buf[20] = {0};
  size_t n = f.read(reinterpret_cast<uint8_t*>(buf), sizeof(buf) - 1);
  f.close();
  String digits;
  for (size_t i = 0; i < n; i++) {
    if (buf[i] >= '0' && buf[i] <= '9') digits += buf[i];
  }
  if (digits.length() == 0) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Base invalida");
    return ESP_FAIL;
  }
  httpd_resp_set_type(req, "text/plain");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, digits.c_str(), digits.length());
}

static esp_err_t saves_base_post_handler(httpd_req_t* req) {
  if (!sd_ready) try_mount_sd();
  if (!store_ready()) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Armazenamento indisponivel");
    return ESP_FAIL;
  }
  String name = sanitize_rom_name(query_param(req, "name"));
  if (name.length() == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Nome invalido");
    return ESP_FAIL;
  }
  SavesLock savesGuard;
  int remaining = req->content_len;
  if (remaining <= 0 || remaining > 16) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Base invalida");
    return ESP_FAIL;
  }
  char buf[17] = {0};
  int rec = 0;
  while (rec < remaining) {
    int r = httpd_req_recv(req, buf + rec, remaining - rec);
    if (r == HTTPD_SOCK_ERR_TIMEOUT) continue;
    if (r <= 0) break;
    rec += r;
  }
  buf[rec] = '\0';
  for (int i = 0; i < rec; i++) {
    if (buf[i] < '0' || buf[i] > '9') {
      httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Base invalida");
      return ESP_FAIL;
    }
  }
  if (rec == 0) {
    httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Base invalida");
    return ESP_FAIL;
  }
  fs::FS* store = active_fs();
  // (sem exists(saves_dir) por request: a pasta e criada na montagem do backend; cada operacao SD custa ~1s neste cartao)
  String finalPath = sram_base_path(name);
  String tmpPath = finalPath + ".tmp";
  File f = store->open(tmpPath, FILE_WRITE);
  if (!f) {
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao gravar base");
    return ESP_FAIL;
  }
  bool ok = f.write(reinterpret_cast<uint8_t*>(buf), rec) == static_cast<size_t>(rec);
  f.close();
  if (!ok) {
    store->remove(tmpPath);
    httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao gravar base");
    return ESP_FAIL;
  }
  if (!store->rename(tmpPath, finalPath)) {
    store->remove(finalPath);
    if (!store->rename(tmpPath, finalPath)) {
      store->remove(tmpPath);
      httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Falha ao finalizar base");
      return ESP_FAIL;
    }
  }
  Serial.printf("[SAVE] base SRAM %s = %s (backend=%s)\n", finalPath.c_str(), buf, store_backend());
  String resp = "{\"ok\":true,\"base\":" + String(buf) + "}";
  httpd_resp_set_type(req, "application/json");
  return httpd_resp_send(req, resp.c_str(), resp.length());
}

static void start_server() {
  httpd_config_t config = HTTPD_DEFAULT_CONFIG();
  config.max_open_sockets = 10; // 2 stations: 6 permanent WebSockets + transient HTTP (bench-tuned, see add-independent-stations tasks 5.x)
  config.max_uri_handlers = 23;
  config.recv_wait_timeout = 30;
  config.send_wait_timeout = 30;
  config.lru_purge_enable = true;
  config.stack_size = 8192;
  config.close_fn = on_socket_close;

  if (httpd_start(&server, &config) != ESP_OK) {
    Serial.println("[HTTP] Falha ao iniciar servidor!");
    return;
  }

  static const httpd_uri_t uri_root = { "/", HTTP_GET, tv_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_pad1 = { "/controle", HTTP_GET, pad_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_pad2 = { "/c", HTTP_GET, pad_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_rom  = { "/rom", HTTP_GET, pad_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_wifi = { "/wifi", HTTP_GET, wifi_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_snes = { "/snes.min.js", HTTP_GET, snes_js_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_nes  = { "/nes.min.js", HTTP_GET, nes_js_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_scan = { "/api/scan", HTTP_GET, scan_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_wpost = { "/api/wifi", HTTP_POST, wifi_post_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_info = { "/api/info", HTTP_GET, info_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_roms_list = { "/api/roms", HTTP_GET, roms_list_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_roms_post = { "/api/roms", HTTP_POST, roms_upload_post_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_roms_file = { "/api/roms/file", HTTP_GET, roms_file_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_roms_del  = { "/api/roms/delete", HTTP_POST, roms_delete_post_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_save_get = { "/api/saves", HTTP_GET, saves_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_save_post = { "/api/saves", HTTP_POST, saves_post_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_save_del = { "/api/saves/delete", HTTP_POST, saves_delete_post_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_save_base_get = { "/api/saves/base", HTTP_GET, saves_base_get_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_save_base_post = { "/api/saves/base", HTTP_POST, saves_base_post_handler, nullptr, false, false, nullptr };
  static const httpd_uri_t uri_ws = { "/ws", HTTP_GET, ws_handler, nullptr, true, false, nullptr };

  httpd_register_uri_handler(server, &uri_root);
  httpd_register_uri_handler(server, &uri_pad1);
  httpd_register_uri_handler(server, &uri_pad2);
  httpd_register_uri_handler(server, &uri_rom);
  httpd_register_uri_handler(server, &uri_wifi);
  httpd_register_uri_handler(server, &uri_snes);
  httpd_register_uri_handler(server, &uri_nes);
  httpd_register_uri_handler(server, &uri_scan);
  httpd_register_uri_handler(server, &uri_wpost);
  httpd_register_uri_handler(server, &uri_info);
  httpd_register_uri_handler(server, &uri_roms_list);
  httpd_register_uri_handler(server, &uri_roms_post);
  httpd_register_uri_handler(server, &uri_roms_file);
  httpd_register_uri_handler(server, &uri_roms_del);
  httpd_register_uri_handler(server, &uri_save_get);
  httpd_register_uri_handler(server, &uri_save_post);
  httpd_register_uri_handler(server, &uri_save_del);
  httpd_register_uri_handler(server, &uri_save_base_get);
  httpd_register_uri_handler(server, &uri_save_base_post);
  httpd_register_uri_handler(server, &uri_ws);
  Serial.println("[HTTP] Servidor Web + WebSocket + LittleFS ROMs iniciado na porta 80");
}

static bool try_connect_sta(const String& ssid, const String& pass, const String& staticIpStr, uint32_t timeoutMs) {
  WiFi.disconnect(true);
  delay(80);
  WiFi.mode(WIFI_STA);
  WiFi.setSleep(false);

  IPAddress ip;
  if (staticIpStr.length() > 0 && ip.fromString(staticIpStr)) {
    IPAddress gw(ip[0], ip[1], ip[2], 1);
    IPAddress mask(255, 255, 255, 0);
    WiFi.config(ip, gw, mask, gw);
    Serial.printf("[WiFi] Tentando IP fixo %s...\n", ip.toString().c_str());
  } else {
    WiFi.config(INADDR_NONE, INADDR_NONE, INADDR_NONE);
    Serial.println("[WiFi] Tentando IP automatico (DHCP)...");
  }

  WiFi.begin(ssid.c_str(), pass.c_str());
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && (millis() - t0) < timeoutMs) {
    set_led((millis() / 120) % 2 == 1);
    delay(60);
  }
  return WiFi.status() == WL_CONNECTED;
}

static void start_wifi() {
  prefs.begin("arcade_wifi", true);
  String ssid = prefs.getString("ssid", "");
  String pass = prefs.getString("pass", "");
  saved_static_ip = prefs.getString("ip", DEFAULT_STATIC_IP);
  prefs.end();
  wifi_configured = (ssid.length() > 0);

  if (ssid.length() > 0) {
    Serial.printf("[WiFi] Conectando em '%s'...\n", ssid.c_str());
    bool ok = try_connect_sta(ssid, pass, saved_static_ip, 8000);
    if (!ok && saved_static_ip.length() > 0) {
      Serial.println("[WiFi] IP fixo nao respondeu, tentando DHCP...");
      ok = try_connect_sta(ssid, pass, "", 6000);
    }
    if (ok) {
      ap_mode = false;
      active_ssid = ssid;
      active_ip = WiFi.localIP().toString();
      MDNS.begin("celoarcade");
      set_led(true);
      Serial.printf("[WiFi] Conectado! TV/PC: http://%s/ (ou http://celoarcade.local/)\n", active_ip.c_str());
      Serial.printf("[WiFi] Controle: http://%s/controle\n", active_ip.c_str());
      return;
    }
    Serial.println("[WiFi] Falhou ao conectar, iniciando Modo AP...");
  }

  ap_mode = true;
  active_ssid = "CELOARCADE";
  WiFi.mode(WIFI_AP_STA);
  WiFi.setSleep(false);
  IPAddress apIp(192, 168, 4, 1);
  IPAddress apMask(255, 255, 255, 0);
  WiFi.softAPConfig(apIp, apIp, apMask);
  WiFi.softAP(active_ssid.c_str());
  active_ip = WiFi.softAPIP().toString();
  MDNS.begin("celoarcade");
  Serial.printf("[WiFi] Modo AP ativo! Rede: %s (sem senha)\n", active_ssid.c_str());
  Serial.printf("[WiFi] TV/PC: http://%s/\n", active_ip.c_str());
  Serial.printf("[WiFi] Wi-Fi Setup: http://%s/wifi\n", active_ip.c_str());
  Serial.printf("[WiFi] Controle: http://%s/controle\n", active_ip.c_str());
}

static void start_fs() {
  fs_ready = LittleFS.begin(true);
  if (fs_ready) {
    if (!LittleFS.exists("/r")) LittleFS.mkdir("/r");
    if (!LittleFS.exists("/saves")) LittleFS.mkdir("/saves");
    Serial.printf("[FS] LittleFS pronto: %u / %u bytes usados\n",
                  static_cast<unsigned>(LittleFS.usedBytes()),
                  static_cast<unsigned>(LittleFS.totalBytes()));
  } else {
    Serial.println("[FS] Falha ao montar LittleFS!");
  }
  try_mount_sd();
  Serial.printf("[FS] Backend ativo: %s\n", store_backend());
}

void setup() {
  pinMode(PIN_LED, OUTPUT);
  set_led(false);
  pinMode(PIN_BOOT, INPUT_PULLUP);

  Serial.begin(115200);
  delay(600);
  Serial.println("\n=== CELO ARCADE ===");

  stations_lock = xSemaphoreCreateMutex();
  saves_mutex = xSemaphoreCreateMutex();
  start_fs();
  start_wifi();
  start_server();
}

void loop() {
  if (restart_pending && millis() >= restart_at_ms) {
    ESP.restart();
  }

  if (digitalRead(PIN_BOOT) == LOW) {
    if (boot_hold_start == 0) boot_hold_start = millis();
    if (millis() - boot_hold_start > 3000) {
      Serial.println("[BOOT] Limpando Wi-Fi salvo e reiniciando em modo AP...");
      prefs.begin("arcade_wifi", false);
      prefs.clear();
      prefs.end();
      for (int i = 0; i < 6; i++) {
        set_led(i % 2 == 1);
        delay(100);
      }
      ESP.restart();
    }
  } else {
    boot_hold_start = 0;
  }

  if (ap_mode) {
    set_led(((millis() / 700) % 2) == 1);
  }
  delay(20);
}
