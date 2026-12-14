#pragma once
// Resistive XPT2046 touch on the CYD's own SPI pins. Coordinates match the landscape screen (320x240).
void touchInit();
bool touchGet(int &x, int &y);
