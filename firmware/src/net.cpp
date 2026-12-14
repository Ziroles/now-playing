#include "net.h"
#include <HTTPClient.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include "secrets.h"

// Mozilla root CAs embedded by board_build.embed_files (tools/make_cert_bundle.py): Cloudflare may change CA.
extern const uint8_t certBundle[] asm("_binary_data_cert_x509_crt_bundle_bin_start");

static WiFiClientSecure tls;
static HTTPClient http;
static Cover covers[2];

static int get(const String &path) {
  http.begin(tls, String(SERVER_URL) + path);
  http.addHeader("Authorization", "Bearer " API_KEY);
  http.setTimeout(8000);
  return http.GET();
}

void netBegin() {
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  tls.setCACertBundle(certBundle);
  http.setReuse(true);  // keep the TLS session between requests: a new handshake takes ~1 s
}

bool netConnected() { return WiFi.status() == WL_CONNECTED; }

int netGet(const String &path, String &body) {
  int code = get(path);
  if (code == 200) body = http.getString();
  http.end();
  return code;
}

const Cover *netCover(const String &key, const String &path, const String &keep) {
  for (Cover &c : covers)
    if (c.id == key) return &c;
  Cover &slot = covers[0].id == keep ? covers[1] : covers[0];
  int code = get(path);
  int len = http.getSize();
  if (code != 200 || len <= 0 || len > 60000) {
    http.end();
    Serial.printf("cover download failed: %d\n", code);
    return nullptr;
  }
  uint8_t *buf = (uint8_t *)malloc(len);
  bool ok = buf && http.getStream().readBytes(buf, len) == (size_t)len;
  http.end();
  if (!ok) { free(buf); return nullptr; }
  free(slot.jpeg);
  slot.id = key;
  slot.jpeg = buf;
  slot.len = len;
  return &slot;
}

String netQuery(const String &value) {
  static const char hex[] = "0123456789ABCDEF";
  String out;
  for (uint8_t c : value) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
    else { out += '%'; out += hex[c >> 4]; out += hex[c & 15]; }
  }
  return out;
}
