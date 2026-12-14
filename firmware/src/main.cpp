#include <Arduino.h>
#include "spotify.h"
#include "touch.h"
#include "ui.h"

void setup() {
  Serial.begin(115200);
  uiInit();
  touchInit();
  spotifyBegin();
}

void loop() {
  spotifyLoop();
  uiLoop();
  delay(5);
}
