// One source at a time, chosen on the settings page and kept in NVS: Spotify uses only Wi-Fi, Apple Music
// only BLE, because the board (no PSRAM) lacks the memory for Wi-Fi + TLS + BLE + JPEG together.
// Changing source saves it and restarts the board.
#include <Arduino.h>
#include <Preferences.h>
#include "apple.h"
#include "spotify.h"
#include "touch.h"
#include "ui.h"

static constexpr uint32_t SETTINGS_TIMEOUT_MS = 20000;

static Preferences prefs;
static Source mode;
static int brightness;
static bool inSettings = false;
static uint32_t settingsTouched;

// True once per tap, with the position where the finger went down.
static bool tapped(int &x, int &y) {
  if (!touchGet(x, y)) return false;
  int ignoredX, ignoredY;
  while (touchGet(ignoredX, ignoredY)) delay(10);
  return true;
}

static void closeSettings() {
  inSettings = false;
  prefs.putUChar("bright", brightness);
  uiInvalidate();
  if (mode == Source::Apple) appleRefresh();
  else spotifyRefresh();
}

static void handleSettingsTap(int x, int y) {
  settingsTouched = millis();
  switch (uiSettingsAction(x, y)) {
    case SettingsAction::Spotify:
    case SettingsAction::Apple: {
      Source chosen = uiSettingsAction(x, y) == SettingsAction::Apple ? Source::Apple : Source::Spotify;
      if (chosen == mode) return;
      prefs.putUChar("mode", (uint8_t)chosen);
      prefs.putUChar("bright", brightness);
      ESP.restart();
    }
    case SettingsAction::Dimmer: brightness = max(10, brightness - 10); uiSetBrightness(brightness); break;
    case SettingsAction::Brighter: brightness = min(100, brightness + 10); uiSetBrightness(brightness); break;
    case SettingsAction::Done: closeSettings(); break;
    case SettingsAction::None: break;
  }
}

void setup() {
  Serial.begin(115200);
  prefs.begin("settings");
  mode = prefs.getUChar("mode", (uint8_t)Source::Spotify) == (uint8_t)Source::Apple ? Source::Apple : Source::Spotify;
  brightness = prefs.getUChar("bright", 100);
  uiInit();
  uiSetBrightness(brightness);
  touchInit();
  if (mode == Source::Apple) appleBegin();
  else spotifyBegin();
}

void loop() {
  int x, y;
  bool tap = tapped(x, y);
  if (inSettings) {
    if (tap) handleSettingsTap(x, y);
    else if (millis() - settingsTouched > SETTINGS_TIMEOUT_MS) closeSettings();
  } else if (tap) {  // shortcut: any tap opens the settings; narrow it to a zone once playback controls exist
    inSettings = true;
    settingsTouched = millis();
    uiShowSettings(mode);
  } else {
    if (mode == Source::Apple) appleLoop();
    else spotifyLoop();
    uiLoop();
  }
  delay(5);
}
