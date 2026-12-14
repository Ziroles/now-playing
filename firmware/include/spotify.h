#pragma once
// Spotify mode: Wi-Fi only, polls the server's /now-playing and downloads cover art.
void spotifyBegin();
void spotifyLoop();
void spotifyRefresh();  // poll now (after the settings page)
