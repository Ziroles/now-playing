// Screen layout and drawing. Partial updates only: static parts are drawn once per track or status,
// the scrolling title and the progress bar are redrawn from small sprites so nothing flickers.
#include "ui.h"
#include <TFT_eSPI.h>
#include <TJpg_Decoder.h>
#include "fonts.h"

static constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3);
}
static constexpr uint16_t BG = 0, TEXT = rgb(225, 240, 240), SUB = rgb(150, 170, 175),
                          DIM = rgb(90, 100, 105), TRACK = rgb(40, 48, 52), WARN = rgb(245, 166, 35);
static constexpr uint16_t ACCENT_SPOTIFY = rgb(30, 215, 96), ACCENT_APPLE = rgb(250, 45, 85);

// Layout, landscape 320x240: cover and play button on the left, text column on the right.
static constexpr int W = 320, H = 240, M = 10;
static constexpr int COVER = 136, COVER_Y = M;
static constexpr int BTN_X = M + COVER / 2, BTN_Y = 180, BTN_R = 20, STATE_Y = 220;
static constexpr int COL_X = M + COVER + 14, COL_W = W - M - COL_X;
static constexpr int HEADER_Y = 20, LINE_Y = 34;
static constexpr int TITLE_Y = 44, TITLE_H = 28, ARTIST_Y = 76;
static constexpr int BAR_Y = 170, BAR_H = 36;
static constexpr int EQ_BARS = 4, EQ_X = W - M - EQ_BARS * 5 + 2;
static constexpr int SCROLL_GAP = 40, SCROLL_PX_PER_S = 30, SCROLL_PAUSE_MS = 2000;

static TFT_eSPI tft;
static TFT_eSprite titleSpr(&tft), barSpr(&tft);

static Source source = Source::Spotify;
static uint16_t accent = ACCENT_SPOTIFY;
static Status shown = Status::Idle;
static bool drawn = false;  // false forces the next show call to redraw everything
static String shownDetail;
static Track cur;
static String titleText;
static int titleW = 0;
static uint32_t scrollStart, lastTitle, lastBar, lastDots;
static bool dots = false;
static int dotStep = 0;
static uint32_t lastEq;

// ---------- text helpers ----------

// Decodes one UTF-8 code point and advances p. Invalid bytes give U+FFFD.
static uint32_t nextCodePoint(const char *&p) {
  uint8_t c = *p++;
  int extra = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
  if (extra < 0) return 0xFFFD;
  uint32_t cp = extra ? c & (0x3F >> extra) : c;
  for (int i = 0; i < extra; i++, p++) {
    if ((*p & 0xC0) != 0x80) return 0xFFFD;  // truncated sequence; also stops at the terminator
    cp = (cp << 6) | (*p & 0x3F);
  }
  return cp;
}

template <size_t N>
static bool inRanges(uint32_t cp, const uint16_t (&ranges)[N][2]) {
  for (auto &r : ranges)
    if (cp >= r[0] && cp <= r[1]) return true;
  return false;
}

static void appendUtf8(String &out, uint32_t cp) {
  if (cp < 0x80) { out += (char)cp; return; }
  if (cp < 0x800) { out += (char)(0xC0 | cp >> 6); out += (char)(0x80 | (cp & 0x3F)); return; }
  out += (char)(0xE0 | cp >> 12); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F));
}

String uiSanitize(const String &text) {
  String out;
  bool lastBad = false;
  for (const char *p = text.c_str(); *p;) {
    uint32_t cp = nextCodePoint(p);
    if (cp >= 0x300 && cp <= 0x36F) continue;  // combining accents (decomposed text): drop silently
    if (cp == '\t' || cp == '\n' || cp == '\r') cp = ' ';
    bool ok = inRanges(cp, TEXT_GLYPHS);
    if (ok) appendUtf8(out, cp);
    else if (!lastBad) out += '?';
    lastBad = !ok;
  }
  out.trim();
  return out;
}

// Cuts text to fit width w, ending with an ellipsis, using the font currently loaded on g.
static String fit(TFT_eSPI &g, String s, int w) {
  if (g.textWidth(s) <= w) return s;
  while (s.length() && g.textWidth(s + "…") > w) {
    int i = s.length() - 1;
    while (i > 0 && (s[i] & 0xC0) == 0x80) i--;  // step back over a whole UTF-8 character
    s.remove(i);
  }
  s.trim();
  return s + "…";
}

// Draws centred text word-wrapped to the screen width; returns the y below the last line.
static int drawCentredWrapped(const String &text, int y, int lineH) {
  tft.setTextDatum(TC_DATUM);
  String line;
  for (int start = 0; start <= (int)text.length();) {
    int sp = text.indexOf(' ', start);
    if (sp < 0) sp = text.length();
    String word = text.substring(start, sp);
    String candidate = line.length() ? line + " " + word : word;
    if (line.length() && tft.textWidth(candidate) > W - 2 * M) {
      tft.drawString(line, W / 2, y);
      y += lineH;
      line = word;
    } else {
      line = candidate;
    }
    start = sp + 1;
  }
  if (line.length()) { tft.drawString(line, W / 2, y); y += lineH; }
  return y;
}

static String formatTime(uint32_t ms) {
  uint32_t s = ms / 1000;
  char buf[12];
  if (s >= 3600) snprintf(buf, sizeof buf, "%u:%02u:%02u", s / 3600, (s / 60) % 60, s % 60);
  else snprintf(buf, sizeof buf, "%u:%02u", s / 60, s % 60);
  return buf;
}

// ---------- pieces of the screen ----------

// "● SPOTIFY" label and a separator line, over the text column (x, w) or the whole width.
static void drawHeader(int x, int w) {
  tft.fillCircle(x + 3, HEADER_Y, 3, accent);
  tft.loadFont(FONT_TEXT);
  tft.setTextColor(accent, BG);
  tft.setTextDatum(ML_DATUM);
  tft.drawString(source == Source::Spotify ? "SPOTIFY" : "APPLE MUSIC", x + 12, HEADER_Y);
  tft.drawFastHLine(x, LINE_Y, w, DIM);
}

// Small equalizer next to the label: bars move while playing, flat when paused.
static void drawEqualizer() {
  for (int i = 0; i < EQ_BARS; i++) {
    int h = cur.playing ? 3 + esp_random() % 12 : 3;
    tft.fillRect(EQ_X + i * 5, HEADER_Y - 8, 3, 16, BG);
    tft.fillRect(EQ_X + i * 5, HEADER_Y + 8 - h, 3, h, cur.playing ? accent : DIM);
  }
}

static uint16_t hsv(float h, float s, float v) {
  h = fmodf(h, 360) / 60;
  float c = v * s, x = c * (1 - fabsf(fmodf(h, 2) - 1)), m = v - c, r = 0, g = 0, b = 0;
  int i = (int)h;
  if (i == 0) { r = c; g = x; } else if (i == 1) { r = x; g = c; } else if (i == 2) { g = c; b = x; }
  else if (i == 3) { g = x; b = c; } else if (i == 4) { r = x; b = c; } else { r = c; b = x; }
  return rgb((r + m) * 255, (g + m) * 255, (b + m) * 255);
}

static String initials(const String &name) {
  String out;
  bool atWordStart = true;
  for (const char *p = name.c_str(); *p && out.length() < 4;) {  // at most 2 letters (Latin-1 = 2 bytes)
    uint32_t cp = nextCodePoint(p);
    if (cp == ' ') { atWordStart = true; continue; }
    if (!atWordStart) continue;
    atWordStart = false;
    if ((cp >= 'a' && cp <= 'z') || (cp >= 0xE0 && cp <= 0xFE && cp != 0xF7)) cp -= 0x20;
    if (inRanges(cp, BIG_GLYPHS) && cp != '#') appendUtf8(out, cp);
  }
  return out.length() ? out : "#";
}

static TFT_eSprite *coverSpr;
static uint16_t coverPixel(uint16_t x, uint16_t y) { return coverSpr->readPixel(x, y); }

// AMS gives no artwork: gradient coloured from the album/artist name, with the artist's initials.
static void drawPlaceholderCover() {
  TFT_eSprite spr(&tft);
  if (!spr.createSprite(COVER, COVER)) { tft.fillRect(M, COVER_Y, COVER, COVER, TRACK); return; }
  uint32_t h = 2166136261u;  // FNV-1a: same name, same colours
  for (char c : cur.album + cur.artist) h = (h ^ (uint8_t)c) * 16777619u;
  float hue = h % 360;
  for (int y = 0; y < COVER; y++) {
    float t = (float)y / (COVER - 1);
    spr.drawFastHLine(0, y, COVER, hsv(hue + 40 * t, 0.6f, 0.6f - 0.4f * t));
  }
  coverSpr = &spr;
  spr.setCallback(coverPixel);  // blend anti-aliased edges with the gradient beneath
  spr.loadFont(FONT_BIG);
  spr.setTextColor(TEXT);
  spr.setTextDatum(MC_DATUM);
  spr.drawString(initials(cur.artist.length() ? cur.artist : cur.title), COVER / 2, COVER / 2);
  spr.unloadFont();
  spr.pushSprite(M, COVER_Y);
  spr.deleteSprite();
}

static void drawTitle() {
  titleSpr.fillSprite(BG);
  titleSpr.setTextColor(TEXT, BG);
  titleSpr.setTextDatum(TL_DATUM);
  int offset = 0;
  if (titleW > COL_W) {  // marquee: pause, scroll one full loop, repeat
    int period = titleW + SCROLL_GAP;
    uint32_t cycle = SCROLL_PAUSE_MS + period * 1000 / SCROLL_PX_PER_S;
    uint32_t t = (millis() - scrollStart) % cycle;
    if (t > SCROLL_PAUSE_MS) offset = (t - SCROLL_PAUSE_MS) * SCROLL_PX_PER_S / 1000;
    titleSpr.drawString(titleText, period - offset, 2);
  }
  titleSpr.drawString(titleText, -offset, 2);
  titleSpr.pushSprite(COL_X, TITLE_Y);
}

static uint32_t positionMs() {
  uint32_t pos = cur.progressMs + (cur.playing ? millis() - cur.receivedAt : 0);
  return min(pos, cur.durationMs);
}

static void drawBar() {
  const int bw = barSpr.width();
  uint32_t pos = positionMs();
  int fill = cur.durationMs ? (int)((uint64_t)bw * pos / cur.durationMs) : 0;
  barSpr.fillSprite(BG);
  barSpr.fillRoundRect(0, 4, bw, 4, 2, TRACK);
  if (fill > 0) barSpr.fillRoundRect(0, 4, max(fill, 4), 4, 2, accent);
  if (cur.durationMs) barSpr.fillCircle(constrain(fill, 6, bw - 7), 6, 6, cur.playing ? TEXT : DIM);
  barSpr.setTextColor(SUB, BG);
  barSpr.setTextDatum(TL_DATUM);
  barSpr.drawString(formatTime(pos), 0, 18);
  barSpr.setTextDatum(TR_DATUM);
  barSpr.drawString(cur.durationMs ? formatTime(cur.durationMs) : "--:--", bw, 18);
  barSpr.pushSprite(COL_X, BAR_Y);
}

// Round button under the cover (pause icon while playing, play icon while paused) and its label.
// Display only for now; playback controls come later.
static void drawPlayState() {
  uint16_t c = cur.playing ? accent : DIM;
  tft.fillRect(M, BTN_Y - BTN_R - 1, COVER, H - (BTN_Y - BTN_R - 1), BG);
  tft.fillSmoothCircle(BTN_X, BTN_Y, BTN_R, c, BG);
  if (cur.playing) {
    tft.fillRect(BTN_X - 7, BTN_Y - 8, 5, 16, BG);
    tft.fillRect(BTN_X + 2, BTN_Y - 8, 5, 16, BG);
  } else {
    tft.fillTriangle(BTN_X - 5, BTN_Y - 9, BTN_X - 5, BTN_Y + 9, BTN_X + 9, BTN_Y, BG);
  }
  tft.loadFont(FONT_TEXT);
  tft.setTextColor(c, BG);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(cur.playing ? "PLAYING" : "PAUSED", BTN_X, STATE_Y);
  drawEqualizer();
}

static void drawTrack() {
  tft.fillScreen(BG);
  drawHeader(COL_X, COL_W);
  if (cur.coverId.length()) tft.fillRect(M, COVER_Y, COVER, COVER, TRACK);  // the caller sends the JPEG next
  else drawPlaceholderCover();
  titleText = uiSanitize(cur.title);
  titleW = titleSpr.textWidth(titleText);
  scrollStart = millis();
  drawTitle();
  tft.loadFont(FONT_TEXT);
  tft.setTextDatum(TL_DATUM);
  tft.setTextColor(SUB, BG);
  tft.drawString(fit(tft, uiSanitize(cur.artist), COL_W), COL_X, ARTIST_Y);
  drawPlayState();
  drawBar();
}

static void drawDots() {
  for (int i = 0; i < 3; i++) tft.fillCircle(W / 2 - 16 + i * 16, 210, 4, i == dotStep % 3 ? accent : TRACK);
  dotStep++;
}

// ---------- settings page ----------

struct Box {
  int x, y, w, h;
  bool hit(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};
// Kept away from the screen edges, where this resistive panel is imprecise.
static constexpr Box BTN_SPOTIFY{20, 62, 134, 44}, BTN_APPLE{166, 62, 134, 44}, BTN_MINUS{20, 136, 48, 40},
                     BTN_PLUS{252, 136, 48, 40}, BTN_DONE{100, 188, 120, 38};
static constexpr int LEVEL_X = 84, LEVEL_W = 152, LEVEL_Y = BTN_MINUS.y + BTN_MINUS.h / 2;
static bool settingsShown = false;
static int brightness = 100;

static void drawButton(const Box &b, const char *label, bool filled, uint16_t colour) {
  tft.fillRoundRect(b.x, b.y, b.w, b.h, 8, filled ? colour : BG);
  if (!filled) tft.drawRoundRect(b.x, b.y, b.w, b.h, 8, DIM);
  tft.setTextColor(filled ? BG : TEXT, filled ? colour : BG);
  tft.setTextDatum(MC_DATUM);
  tft.drawString(label, b.x + b.w / 2, b.y + b.h / 2);
}

static void drawBrightness() {
  int fill = LEVEL_W * brightness / 100;
  tft.fillRect(LEVEL_X - 8, BTN_MINUS.y, LEVEL_W + 16, BTN_MINUS.h, BG);
  tft.fillRoundRect(LEVEL_X, LEVEL_Y - 3, LEVEL_W, 6, 3, TRACK);
  tft.fillRoundRect(LEVEL_X, LEVEL_Y - 3, fill, 6, 3, accent);
  tft.fillSmoothCircle(LEVEL_X + fill, LEVEL_Y, 7, TEXT, BG);
  tft.loadFont(FONT_TEXT);
  tft.setTextColor(SUB, BG);
  tft.setTextDatum(TR_DATUM);
  tft.fillRect(240, 112, 60, 20, BG);
  tft.drawString(String(brightness) + "%", 300, 114);
}

void uiShowSettings(Source active) {
  settingsShown = true;
  drawn = false;
  tft.fillScreen(BG);
  tft.fillCircle(M + 3, HEADER_Y, 3, accent);
  tft.loadFont(FONT_TEXT);
  tft.setTextColor(accent, BG);
  tft.setTextDatum(ML_DATUM);
  tft.drawString("SETTINGS", M + 12, HEADER_Y);
  tft.drawFastHLine(M, LINE_Y, W - 2 * M, DIM);
  tft.setTextColor(SUB, BG);
  tft.setTextDatum(TL_DATUM);
  tft.drawString("SOURCE", 20, 40);
  tft.drawString("BRIGHTNESS", 20, 114);
  drawButton(BTN_SPOTIFY, "SPOTIFY", active == Source::Spotify, ACCENT_SPOTIFY);
  drawButton(BTN_APPLE, "APPLE MUSIC", active == Source::Apple, ACCENT_APPLE);
  drawButton(BTN_DONE, "DONE", true, TEXT);
  tft.loadFont(FONT_TITLE);
  drawButton(BTN_MINUS, "-", false, accent);
  drawButton(BTN_PLUS, "+", false, accent);
  drawBrightness();
}

SettingsAction uiSettingsAction(int x, int y) {
  if (BTN_SPOTIFY.hit(x, y)) return SettingsAction::Spotify;
  if (BTN_APPLE.hit(x, y)) return SettingsAction::Apple;
  if (BTN_MINUS.hit(x, y)) return SettingsAction::Dimmer;
  if (BTN_PLUS.hit(x, y)) return SettingsAction::Brighter;
  if (BTN_DONE.hit(x, y)) return SettingsAction::Done;
  return SettingsAction::None;
}

void uiSetBrightness(int percent) {
  brightness = constrain(percent, 10, 100);
  ledcWrite(0, brightness * 255 / 100);
  if (settingsShown) drawBrightness();
}

void uiInvalidate() {
  settingsShown = false;
  drawn = false;
}

// ---------- public API ----------

static bool pushJpegBlock(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *bitmap) {
  tft.pushImage(x, y, w, h, bitmap);
  return true;
}

void uiInit() {
  tft.init();
  // This panel looks washed out with the ILI9341_2 init (no gamma tables): re-selecting gamma curve 1
  // fixes it (TFT_eSPI discussion #3018).
  tft.writecommand(0x26);
  tft.writedata(2);
  delay(120);
  tft.writecommand(0x26);
  tft.writedata(1);
  tft.setRotation(1);
  tft.setTextWrap(false, false);
  tft.fillScreen(BG);
  ledcSetup(0, 5000, 8);
  ledcAttachPin(TFT_BL, 0);
  ledcWrite(0, brightness * 255 / 100);
  titleSpr.createSprite(COL_W, TITLE_H);
  titleSpr.setTextWrap(false, false);
  titleSpr.loadFont(FONT_TITLE);
  barSpr.createSprite(COL_W, BAR_H);
  barSpr.setTextWrap(false, false);
  barSpr.loadFont(FONT_TEXT);
  TJpgDec.setCallback(pushJpegBlock);
}

void uiSetSource(Source s) {
  if (s == source) return;
  source = s;
  accent = s == Source::Spotify ? ACCENT_SPOTIFY : ACCENT_APPLE;
  drawn = false;
}

void uiShowStatus(Status status, const String &detail) {
  if (drawn && status == shown && detail == shownDetail) return;
  drawn = true;
  shown = status;
  shownDetail = detail;
  const char *title = "", *hint = "";
  bool error = false;
  switch (status) {
    case Status::ConnectingWifi: title = "Connecting to Wi-Fi…"; break;
    case Status::WaitingPhone: title = "Waiting for iPhone"; hint = "Pair “Now Playing” in Settings › Bluetooth"; break;
    case Status::Idle: title = "Nothing playing"; hint = "Start some music"; break;
    case Status::ReauthNeeded: title = "Spotify login needed"; hint = "Open music.grdr.fr/login"; error = true; break;
    case Status::BadApiKey: title = "Invalid API key"; hint = "Server returned 401: check secrets.h"; error = true; break;
    case Status::NetworkError: title = "Network error"; error = true; break;
    case Status::Playing: break;  // uiShowTrack draws this one
  }
  tft.fillScreen(BG);
  drawHeader(M, W - 2 * M);
  tft.fillRoundRect(W / 2 - 20, 72, 40, 4, 2, error ? WARN : accent);
  tft.loadFont(FONT_TITLE);
  tft.setTextColor(TEXT, BG);
  int y = drawCentredWrapped(title, 92, 30);
  tft.loadFont(FONT_TEXT);
  tft.setTextColor(SUB, BG);
  drawCentredWrapped(uiSanitize(detail.length() ? detail : String(hint)), y + 10, 22);
  dots = status == Status::ConnectingWifi || status == Status::WaitingPhone;
  if (dots) drawDots();
}

void uiShowCover(const uint8_t *jpeg, size_t len) {
  if (shown != Status::Playing) return;
  tft.setSwapBytes(true);
  TJpgDec.drawJpg(M, COVER_Y, jpeg, len);
  tft.setSwapBytes(false);
}

bool uiShowTrack(const Track &t) {
  bool same = drawn && shown == Status::Playing && t.title == cur.title && t.artist == cur.artist &&
              t.album == cur.album && t.coverId == cur.coverId;
  bool playChanged = t.playing != cur.playing;
  cur = t;
  drawn = true;
  shown = Status::Playing;
  dots = false;
  if (!same) drawTrack();
  else {
    if (playChanged) drawPlayState();
    drawBar();  // position may have jumped
  }
  return !same;
}

void uiLoop() {
  uint32_t now = millis();
  if (shown == Status::Playing) {
    if (titleW > COL_W && now - lastTitle >= 33) { lastTitle = now; drawTitle(); }
    if (now - lastBar >= 250) { lastBar = now; drawBar(); }
    if (cur.playing && now - lastEq >= 150) { lastEq = now; drawEqualizer(); }
  } else if (dots && now - lastDots >= 400) {
    lastDots = now;
    drawDots();
  }
}
