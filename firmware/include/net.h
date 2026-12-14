#pragma once
#include <Arduino.h>
// Wi-Fi and HTTPS to the server (SERVER_URL and API_KEY in secrets.h), shared by both modes.

struct Cover {
  String id;
  uint8_t *jpeg = nullptr;
  size_t len = 0;
};

void netBegin();
bool netConnected();
int netGet(const String &path, String &body);  // HTTP status, negative on connection errors; body set on 200
// Cover JPEG from the server, cached in two slots: downloaded if needed into the slot not holding `keep`.
const Cover *netCover(const String &id, const String &keep);
String netQuery(const String &value);  // percent-encodes a query string value
