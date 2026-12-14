#include "apple.h"
#include <ArduinoJson.h>
#include <NimBLEDevice.h>
#include <mutex>
#include "net.h"
#include "ui.h"

// Apple Media Service, from Apple's "Apple Media Service Reference".
static const NimBLEUUID AMS("89D3502B-0F36-433A-8EF4-C502AD55F8DC");
static const NimBLEUUID ENTITY_UPDATE("2F7CABCE-808D-411F-9A0C-BB92BA96C102");
enum : uint8_t { ENTITY_PLAYER = 0, ENTITY_TRACK = 2 };
enum : uint8_t { PLAYER_PLAYBACK_INFO = 1 };
enum : uint8_t { TRACK_ARTIST = 0, TRACK_ALBUM = 1, TRACK_TITLE = 2, TRACK_DURATION = 3 };
static constexpr uint32_t RETRY_MS = 2000;
static constexpr uint32_t SETTLE_MS = 500;  // AMS sends title, artist... one by one: wait for the burst to end

static NimBLEServer *server;
static volatile uint16_t conn = BLE_HS_CONN_HANDLE_NONE;
static volatile bool encrypted = false, subscribed = false;
static uint32_t lastTry;

// Written by the BLE task (notifications), read by loop().
static std::mutex lock;
static Track track;
static bool changed = false;
static volatile uint32_t changedAt;

// Loop side.
static Track shown;
static String lookedUp, foundCover;  // "artist\ntitle" last looked up on the server, and its cover id

// Notification: [entity, attribute, flags, UTF-8 value...].
// shortcut: values cut at the MTU (flag bit 0) are shown truncated; read them through Entity Attribute if it matters.
static void onEntityUpdate(NimBLERemoteCharacteristic *, uint8_t *data, size_t len, bool) {
  if (len < 3) return;
  std::string raw((const char *)data + 3, len - 3);
  String value(raw.c_str());
  std::lock_guard<std::mutex> guard(lock);
  if (data[0] == ENTITY_PLAYER && data[1] == PLAYER_PLAYBACK_INFO) {
    int state = 0;
    float rate = 0, elapsed = 0;
    sscanf(raw.c_str(), "%d,%f,%f", &state, &rate, &elapsed);  // "PlaybackState,PlaybackRate,ElapsedTime"
    track.playing = state == 1;
    track.progressMs = elapsed * 1000;
    track.receivedAt = millis();
  } else if (data[0] == ENTITY_TRACK) {
    switch (data[1]) {
      case TRACK_ARTIST: track.artist = value; break;
      case TRACK_ALBUM: track.album = value; break;
      case TRACK_TITLE:
        if (value != track.title) { track.progressMs = 0; track.receivedAt = millis(); }  // new track starts at 0
        track.title = value;
        break;
      case TRACK_DURATION: track.durationMs = atof(raw.c_str()) * 1000; break;
    }
  } else {
    return;
  }
  changed = true;
  changedAt = millis();
}

class Callbacks : public NimBLEServerCallbacks {
  void onConnect(NimBLEServer *, NimBLEConnInfo &info) override {
    conn = info.getConnHandle();
    NimBLEDevice::startSecurity(conn);  // AMS only answers on an encrypted (bonded) link
  }
  void onAuthenticationComplete(NimBLEConnInfo &info) override {
    encrypted = info.isEncrypted();
    Serial.printf("BLE pairing %s\n", encrypted ? "ok" : "failed");
  }
  void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int reason) override {
    Serial.printf("BLE disconnected (%d)\n", reason);
    conn = BLE_HS_CONN_HANDLE_NONE;
    encrypted = subscribed = false;
  }
} callbacks;

static bool subscribe() {
  NimBLEClient *client = server->getClient(conn);
  NimBLERemoteService *ams = client ? client->getService(AMS) : nullptr;
  NimBLERemoteCharacteristic *update = ams ? ams->getCharacteristic(ENTITY_UPDATE) : nullptr;
  if (!update || !update->subscribe(true, onEntityUpdate)) return false;
  const uint8_t player[] = {ENTITY_PLAYER, PLAYER_PLAYBACK_INFO};
  const uint8_t trackAttrs[] = {ENTITY_TRACK, TRACK_ARTIST, TRACK_ALBUM, TRACK_TITLE, TRACK_DURATION};
  return update->writeValue(trackAttrs, sizeof trackAttrs, true) && update->writeValue(player, sizeof player, true);
}

// AMS sends no artwork: the server finds the cover on Spotify from the artist and title.
static String lookupCover(const Track &t) {
  String body;
  int code = netGet("/cover-search?artist=" + netQuery(t.artist) + "&title=" + netQuery(t.title), body);
  Serial.printf("cover search: %d, free heap %u\n", code, ESP.getFreeHeap());
  JsonDocument doc;
  if (code != 200 || deserializeJson(doc, body)) return "";
  return doc["cover_id"] | "";
}

void appleBegin() {
  uiSetSource(Source::Apple);
  uiShowStatus(Status::WaitingPhone);
  NimBLEDevice::init("Now Playing");
  NimBLEDevice::setSecurityAuth(true, false, true);  // bonding, no MITM (no screen code), secure connections
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
  server = NimBLEDevice::createServer();
  server->setCallbacks(&callbacks);
  server->advertiseOnDisconnect(true);

  // Soliciting AMS is what makes iOS list the board in Settings > Bluetooth and offer to pair.
  NimBLEAdvertisementData adv, scan;
  adv.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
  uint8_t solicit[18] = {17, 0x15};  // length, "List of 128-bit Service Solicitation UUIDs"
  memcpy(solicit + 2, AMS.getValue(), 16);  // NimBLE keeps UUIDs little-endian, as advertising wants
  adv.addData(solicit, sizeof solicit);
  scan.setName("Now Playing");
  NimBLEAdvertising *advertising = NimBLEDevice::getAdvertising();
  advertising->setAdvertisementData(adv);
  advertising->setScanResponseData(scan);
  advertising->enableScanResponse(true);
  advertising->start();
  netBegin();  // after BLE, which needs its memory in one piece; Wi-Fi only fetches covers here
}

void appleLoop() {
  if (conn == BLE_HS_CONN_HANDLE_NONE) { uiShowStatus(Status::WaitingPhone); return; }
  if (!encrypted) { uiShowStatus(Status::WaitingPhone, "Tap Pair on the iPhone"); return; }
  if (!subscribed) {
    if (millis() - lastTry < RETRY_MS) return;
    lastTry = millis();
    subscribed = subscribe();
    Serial.printf("AMS subscribe %s\n", subscribed ? "ok" : "failed");
    return;
  }
  bool fresh = false;
  {
    std::lock_guard<std::mutex> guard(lock);
    if (changed) {
      changed = false;
      fresh = true;
      shown = track;
    }
  }
  if (shown.title.isEmpty()) { uiShowStatus(Status::Idle); return; }
  String key = shown.artist + "\n" + shown.title;
  if (fresh) {
    shown.coverId = key == lookedUp ? foundCover : "";
    if (uiShowTrack(shown) && shown.coverId.length())
      if (const Cover *c = netCover(shown.coverId, "")) uiShowCover(c->jpeg, c->len);
  }
  if (key != lookedUp && netConnected() && millis() - changedAt > SETTLE_MS) {
    lookedUp = key;
    foundCover = lookupCover(shown);
    if (foundCover.length()) appleRefresh();  // show it again, now with the cover
  }
}

void appleRefresh() {
  std::lock_guard<std::mutex> guard(lock);
  changed = true;
}
