#pragma once
#include <Arduino.h>

enum class Source : uint8_t { Spotify, Apple };

// What the screen shows. Playing covers both "playing" and "paused" (see Track::playing).
enum class Status : uint8_t { Playing, Idle, ConnectingWifi, WaitingPhone, ReauthNeeded, BadApiKey, NetworkError };

struct Track {
  String title, artist, album;  // album is not shown, it only seeds the placeholder colours
  String coverId;          // empty = no artwork, show the placeholder
  uint32_t progressMs = 0;  // position when the data was received
  uint32_t durationMs = 0;
  bool playing = false;
  uint32_t receivedAt = 0;  // millis() when progressMs was read, for local interpolation
};

void uiInit();                    // display + backlight, once at boot
void uiSetSource(Source source);  // accent colour and header label
void uiShowStatus(Status status, const String &detail = "");
// Cheap to call often: redraws only what changed. Returns true when the whole track screen was redrawn,
// in which case a track with a coverId expects uiShowCover() next.
bool uiShowTrack(const Track &track);
void uiShowCover(const uint8_t *jpeg, size_t len);  // baseline JPEG, COVER x COVER pixels
void uiLoop();                     // animations: title scroll, progress bar, waiting dots

// Settings page. Buttons hit-tested by uiSettingsAction(); the caller acts and saves.
enum class SettingsAction : uint8_t { None, Spotify, Apple, Dimmer, Brighter, Done };
void uiShowSettings(Source active);
SettingsAction uiSettingsAction(int x, int y);
void uiSetBrightness(int percent);  // 10..100, applied at once (and redrawn if the settings page is shown)
void uiInvalidate();                // leaving the settings page: the next show call redraws everything

// UTF-8 text with every code point the fonts lack replaced (runs of them become one '?').
String uiSanitize(const String &text);
