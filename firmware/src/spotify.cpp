#include "spotify.h"
#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <esp_bt.h>
#include "net.h"
#include "ui.h"

static constexpr uint32_t POLL_MS = 3000;
static constexpr int ERRORS_BEFORE_SCREEN = 3;  // ride out a few dropped polls without wiping the track

static uint32_t lastPoll;
static int errors;
static constexpr uint32_t PREFETCH_MS = 20000;  // download the next cover this close to the end of a track
static constexpr uint32_t CONFIRM_MS = 1000;    // after switching on our own, ask the server this soon
static constexpr uint32_t STALE_MS = 5000;      // ...and ignore it still reporting the old track meanwhile

static Track current, upcoming;  // last track shown; what the server says plays next
static String switchedFrom;    // title we left when switching to `upcoming` at the predicted end
static uint32_t switchedAt;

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

static String coverPath(const String &id) { return "/cover/" + id + ".jpg"; }

static void show(const Track &t) {
  current = t;
  if (!uiShowTrack(t) || t.coverId.isEmpty()) return;
  if (const Cover *c = netCover(t.coverId, coverPath(t.coverId), upcoming.coverId)) uiShowCover(c->jpeg, c->len);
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
  String body;
  int code = netGet("/now-playing", body);
  Serial.printf("now-playing: %d, free heap %u\n", code, ESP.getFreeHeap());
  if (code != 200) { fail(code); return; }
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
  if (upcoming.coverId.length() && remainingMs(t) < PREFETCH_MS) netCover(upcoming.coverId, coverPath(upcoming.coverId), t.coverId);
}

void spotifyBegin() {
  esp_bt_controller_mem_release(ESP_BT_MODE_BTDM);  // ~70 KB the BLE code reserves; this mode never uses BLE
  uiSetSource(Source::Spotify);
  uiShowStatus(Status::ConnectingWifi);
  netBegin();
}

void spotifyLoop() {
  if (!netConnected()) {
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
