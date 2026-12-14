// Step b: full interface with fake data. Tap the screen to go to the next scene.
#include <Arduino.h>
#include "touch.h"
#include "ui.h"

static int scene = 0;

static Track track(const char *title, const char *artist, const char *album, uint32_t pos, uint32_t dur, bool playing) {
  Track t;
  t.title = title; t.artist = artist; t.album = album;
  t.progressMs = pos; t.durationMs = dur; t.playing = playing; t.receivedAt = millis();
  return t;
}

static void showScene(int i) {
  switch (i) {
    case 0: uiSetSource(Source::Spotify);
      uiShowTrack(track("Ça va aller, même si l'été s'éloigne (Version acoustique)", "Zaz & Gaël Faye",
                        "Éphémère — Édition de luxe", 83000, 241000, true)); break;
    case 1: uiShowTrack(track("Formidable", "Stromae", "Racine carrée", 120000, 214000, false)); break;
    case 2: uiSetSource(Source::Apple);
      uiShowTrack(track("Группа крови", "Кино", "Группа крови", 15000, 285000, true)); break;
    case 3: uiShowTrack(track("夜に駆ける (Racing into the Night)", "YOASOBI", "THE BOOK 🎵", 4000, 261000, true)); break;
    case 4: uiShowStatus(Status::WaitingPhone); break;
    case 5: uiSetSource(Source::Spotify); uiShowStatus(Status::ConnectingWifi); break;
    case 6: uiShowStatus(Status::Idle); break;
    case 7: uiShowStatus(Status::ReauthNeeded); break;
    case 8: uiShowStatus(Status::BadApiKey); break;
    case 9: uiShowStatus(Status::NetworkError, "HTTP -1: connection refused"); break;
  }
  Serial.printf("scene %d, free heap %u, largest block %u\n", i, ESP.getFreeHeap(), ESP.getMaxAllocHeap());
}

void setup() {
  Serial.begin(115200);
  uiInit();
  touchInit();
  showScene(scene);
}

void loop() {
  int x, y;
  if (touchGet(x, y)) {
    while (touchGet(x, y)) delay(10);  // act on release
    scene = (scene + 1) % 10;
    showScene(scene);
  }
  uiLoop();
  delay(5);
}
