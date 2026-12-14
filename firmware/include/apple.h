#pragma once
// Apple Music mode: BLE only. The board advertises, the iPhone pairs with it, then the board reads
// the Apple Media Service (AMS) on that connection. Works with any player on the iPhone (Spotify too).
void appleBegin();
void appleLoop();
void appleRefresh();  // show the current track again (after the settings page)
