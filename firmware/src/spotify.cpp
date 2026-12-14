#include "spotify.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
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
static String coverId;      // cover currently held in coverJpeg
static uint8_t *coverJpeg;  // last downloaded cover, redrawn whenever the track screen is redrawn
static size_t coverLen;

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

static bool downloadCover(const String &id) {
  int code = get("/cover/" + id + ".jpg");
  int len = http.getSize();
  if (code != 200 || len <= 0 || len > 60000) { http.end(); return false; }
  uint8_t *buf = (uint8_t *)malloc(len);
  bool ok = buf && http.getStream().readBytes(buf, len) == (size_t)len;
  http.end();
  if (!ok) { free(buf); return false; }
  free(coverJpeg);
  coverJpeg = buf;
  coverLen = len;
  coverId = id;
  return true;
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
  Track t;
  t.title = doc["title"] | "";
  t.artist = doc["artist"] | "";
  t.album = doc["album"] | "";
  t.coverId = doc["cover_id"] | "";
  t.playing = doc["is_playing"] | false;
  t.progressMs = doc["progress_ms"] | 0;
  t.durationMs = doc["duration_ms"] | 0;
  t.receivedAt = millis();
  if (!uiShowTrack(t) || t.coverId.isEmpty()) return;
  if (t.coverId == coverId || downloadCover(t.coverId)) uiShowCover(coverJpeg, coverLen);
  else Serial.println("cover download failed");
}

void spotifyBegin() {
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
  if (lastPoll && millis() - lastPoll < POLL_MS) return;
  lastPoll = millis();
  poll();
}
