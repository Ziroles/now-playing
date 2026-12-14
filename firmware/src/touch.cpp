#include "touch.h"
#include <Arduino.h>
#include <SPI.h>
#include <XPT2046_Touchscreen.h>

static SPIClass touchSpi(VSPI);
static XPT2046_Touchscreen ts(33, 36);  // CS, IRQ

void touchInit() {
  touchSpi.begin(25, 39, 32, 33);  // SCLK, MISO, MOSI, CS
  ts.begin(touchSpi);
  ts.setRotation(1);
}

bool touchGet(int &x, int &y) {
  if (!ts.touched()) return false;
  TS_Point p = ts.getPoint();
  // Raw range measured on this board; the edges of this cheap panel are imprecise.
  x = constrain(map(p.x, 111, 3842, 0, 320), 0, 319);
  y = constrain(map(p.y, 225, 3870, 0, 240), 0, 239);
  return true;
}
