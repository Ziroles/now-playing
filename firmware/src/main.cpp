// Step a: hardware test. Labelled colour bars, backlight fade, then draw where touched.
#include <Arduino.h>
#include <SPI.h>
#include <TFT_eSPI.h>
#include <XPT2046_Touchscreen.h>

// Touch controller has its own SPI pins on the CYD.
#define TOUCH_CS 33
#define TOUCH_IRQ 36
SPIClass touchSpi(VSPI);
XPT2046_Touchscreen ts(TOUCH_CS, TOUCH_IRQ);
TFT_eSPI tft;

// Raw XPT2046 range measured on this board (edges of a cheap resistive panel are imprecise).
static bool getTouch(int &x, int &y) {
  if (!ts.touched()) return false;
  TS_Point p = ts.getPoint();
  static int x0 = 9999, x1 = 0, y0 = 9999, y1 = 0;
  x0 = min(x0, (int)p.x); x1 = max(x1, (int)p.x); y0 = min(y0, (int)p.y); y1 = max(y1, (int)p.y);
  char buf[48];
  snprintf(buf, sizeof buf, "x %d-%d  y %d-%d   ", x0, x1, y0, y1);
  tft.setTextColor(TFT_WHITE, TFT_BLACK);
  tft.drawString(buf, 4, 222, 2);
  x = constrain(map(p.x, 111, 3842, 0, 320), 0, 319);
  y = constrain(map(p.y, 225, 3870, 0, 240), 0, 239);
  return true;
}

void setup() {
  Serial.begin(115200);
  touchSpi.begin(25, 39, 32, TOUCH_CS);  // SCLK, MISO, MOSI, CS
  ts.begin(touchSpi);
  ts.setRotation(1);
  tft.init();
  tft.setRotation(1);  // landscape 320x240
  ledcSetup(0, 5000, 8);
  ledcAttachPin(TFT_BL, 0);

  const uint32_t colours[] = {TFT_RED, TFT_GREEN, TFT_BLUE, TFT_WHITE};
  const char *names[] = {"ROUGE", "VERT", "BLEU", "BLANC"};
  tft.fillScreen(TFT_BLACK);
  for (int i = 0; i < 4; i++) {
    tft.fillRect(i * 80, 0, 80, 200, colours[i]);
    tft.setTextColor(i == 3 ? TFT_BLACK : TFT_WHITE);
    tft.drawCentreString(names[i], i * 80 + 40, 90, 2);
  }
  tft.setTextColor(TFT_WHITE);
  tft.drawString("Glisse le long des 4 bords", 4, 204, 2);
  for (int b = 255; b >= 10; b -= 5) { ledcWrite(0, b); delay(15); }
  for (int b = 10; b <= 255; b += 5) { ledcWrite(0, b); delay(15); }
}

void loop() {
  static int px = -1, py = -1;
  int x, y;
  if (getTouch(x, y)) {
    if (px >= 0) tft.drawWideLine(px, py, x, y, 3, TFT_GREEN);
    px = x; py = y;
    Serial.printf("touch %d,%d\n", x, y);
  } else px = -1;
  delay(10);
}
