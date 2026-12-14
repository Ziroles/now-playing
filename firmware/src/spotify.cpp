#include "spotify.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <esp_bt.h>
#include "secrets.h"
#include "ui.h"

// Mozilla root CAs embedded by board_build.embed_files (tools/make_cert_bundle.py): Cloudflare may change CA.
extern const uint8_t certBundle[] asm("_binary_data_cert_x509_crt_bundle_bin_start");

static constexpr uint32_t POLL_MS = 3000;
static constexpr int ERRORS_BEFORE_SCREEN = 3;  // ride out a few dropped polls without wiping the track

static WiFiClientSecure tls;
static HTTPClient http;
static uint32_t lastPoll;
static int errors;
static constexpr uint32_t PREFETCH_MS = 20000;  // download the next cover this close to the end of a track
static constexpr uint32_t CONFIRM_MS = 1000;    // after switching on our own, ask the server this soon
static constexpr uint32_t STALE_MS = 5000;      // ...and ignore it still reporting the old track meanwhile

struct Cover {
  String id;
  uint8_t *jpeg = nullptr;
  size_t len = 0;
};
static Cover covers[2];        // the cover on screen and the next track's, prefetched
static Track current, upcoming;  // last track shown; what the server says plays next
static String switchedFrom;    // title we left when switching to `upcoming` at the predicted end
static uint32_t switchedAt;

static int get(const String &path) {
  http.begin(tls, String(SERVER_URL) + path);
  http.addHeader("Authorization", "Bearer " API_KEY);
  http.setTimeout(8000);
  return http.GET();
}

static void fail(int code) {
  if (code == 401) { uiShowStatus(Status::BadApiKey); return; }  // no point retrying quietly
  if (++errors < ERRORS_BEFORE_SCREEN) return;
  if (code == 429) uiShowStatus(Status::NetworkError, "Blocked after failed logins (429)");
  else if (code < 0) uiShowStatus(Status::NetworkError, HTTPClient::errorToString(code));
  else uiShowStatus(Status::NetworkError, "Server error " + String(code));
}

static uint32_t remainingMs(const Track &t) {
  uint32_t pos = t.progressMs + (t.playing ? millis() - t.receivedAt : 0);
  return pos >= t.durationMs ? 0 : t.durationMs - pos;
}

// The cover with this id, downloaded if needed into the slot that does not hold `keep`.
static Cover *cover(const String &id, const String &keep) {
  for (Cover &c : covers)
    if (c.id == id) return &c;
  Cover &slot = covers[0].id == keep ? covers[1] : covers[0];
  int code = get("/cover/" + id + ".jpg");
  int len = http.getSize();
  if (code != 200 || len <= 0 || len > 60000) {
    http.end();
    Serial.printf("cover download failed: %d\n", code);
    return nullptr;
  }
  uint8_t *buf = (uint8_t *)malloc(len);
  bool ok = buf && http.getStream().readBytes(buf, len) == (size_t)len;
  http.end();
  if (!ok) { free(buf); return nullptr; }
  free(slot.jpeg);
  slot.id = id;
  slot.jpeg = buf;
  slot.len = len;
  return &slot;
}

static void show(const Track &t) {
  current = t;
  if (!uiShowTrack(t) || t.coverId.isEmpty()) return;
  if (Cover *c = cover(t.coverId, upcoming.coverId)) uiShowCover(c->jpeg, c->len);
}

static Track readTrack(JsonVariantConst j) {
  Track t;
  t.title = j["title"] | "";
  t.artist = j["artist"] | "";
  t.album = j["album"] | "";
  t.coverId = j["cover_id"] | "";
  t.playing = j["is_playing"] | false;
  t.progressMs = j["progress_ms"] | 0;
  t.durationMs = j["duration_ms"] | 0;
  t.receivedAt = millis();
  return t;
}

static void poll() {
  int code = get("/now-playing");
  Serial.printf("now-playing: %d, free heap %u\n", code, ESP.getFreeHeap());
  if (code != 200) { http.end(); fail(code); return; }
  String body = http.getString();
  http.end();
  JsonDocument doc;
  if (deserializeJson(doc, body)) { fail(0); return; }
  errors = 0;
  String state = doc["state"] | "";
  if (state == "reauth") { uiShowStatus(Status::ReauthNeeded); return; }
  if (state != "playing") { uiShowStatus(Status::Idle); return; }
  Track t = readTrack(doc.as<JsonVariantConst>());
  if (switchedAt && millis() - switchedAt < STALE_MS && t.title == switchedFrom) return;  // Spotify lagging behind us
  switchedAt = 0;
  upcoming = doc["next"].isNull() ? Track() : readTrack(doc["next"]);
  show(t);
  if (upcoming.coverId.length() && remainingMs(t) < PREFETCH_MS) cover(upcoming.coverId, t.coverId);
}

void spotifyBegin() {
  esp_bt_controller_mem_release(ESP_BT_MODE_BTDM);  // ~70 KB the BLE code reserves; this mode never uses BLE
  uiSetSource(Source::Spotify);
  uiShowStatus(Status::ConnectingWifi);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  tls.setCACertBundle(certBundle);
  http.setReuse(true);  // keep the TLS session between polls: a new handshake takes ~1 s
}

void spotifyLoop() {
  if (WiFi.status() != WL_CONNECTED) {
    uiShowStatus(Status::ConnectingWifi);
    lastPoll = 0;
    return;
  }
  // The track should have ended: show the next one now (its cover is prefetched), then confirm with the server.
  if (current.playing && current.durationMs && !switchedAt && upcoming.title.length() && remainingMs(current) == 0) {
    switchedFrom = current.title;
    switchedAt = millis();
    Track t = upcoming;
    t.playing = true;
    t.receivedAt = millis();
    show(t);
    lastPoll = millis() - POLL_MS + CONFIRM_MS;
    return;
  }
  if (lastPoll && millis() - lastPoll < POLL_MS) return;
  lastPoll = millis();
  poll();
}

void spotifyRefresh() { lastPoll = 0; }
