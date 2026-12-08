#include "WsSettings.h"
#include <Arduino.h>
#include <Preferences.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static void copyStr(char* dest, size_t cap, const char* src) {
  strncpy(dest, src ? src : "", cap - 1);
  dest[cap - 1] = 0;
}

void WsSettings::load() {
  copyStr(url, sizeof(url), WS_SERVER_URL);
  copyStr(token, sizeof(token), WS_DEVICE_TOKEN);
  copyStr(cf_id, sizeof(cf_id), WS_CF_ACCESS_ID);
  copyStr(cf_secret, sizeof(cf_secret), WS_CF_ACCESS_SECRET);

  Preferences prefs;
  if (prefs.begin("ws", true)) {
    if (prefs.isKey("url"))   prefs.getString("url", url, sizeof(url));
    if (prefs.isKey("token")) prefs.getString("token", token, sizeof(token));
    if (prefs.isKey("cfid"))  prefs.getString("cfid", cf_id, sizeof(cf_id));
    if (prefs.isKey("cfsec")) prefs.getString("cfsec", cf_secret, sizeof(cf_secret));
    prefs.end();
  }
  parseUrl();
}

bool WsSettings::save() {
  Preferences prefs;
  if (!prefs.begin("ws", false)) return false;
  prefs.putString("url", url);
  prefs.putString("token", token);
  prefs.putString("cfid", cf_id);
  prefs.putString("cfsec", cf_secret);
  prefs.end();
  return parseUrl();
}

bool WsSettings::parseUrl() {
  host[0] = 0; path[0] = 0; port = 0; secure = false;
  const char* p = url;
  if (strncmp(p, "wss://", 6) == 0) { secure = true; p += 6; }
  else if (strncmp(p, "ws://", 5) == 0) { p += 5; }
  else return false;

  const char* host_end = p;
  while (*host_end && *host_end != ':' && *host_end != '/') host_end++;
  size_t hl = host_end - p;
  if (hl == 0 || hl >= sizeof(host)) return false;
  memcpy(host, p, hl);
  host[hl] = 0;

  p = host_end;
  port = secure ? 443 : 80;
  if (*p == ':') {
    p++;
    long v = strtol(p, (char**)&p, 10);
    if (v <= 0 || v > 65535) return false;
    port = (uint16_t)v;
  }
  copyStr(path, sizeof(path), *p ? p : "/");
  return true;
}

int WsSettings::buildHeaders(char* dest, int cap, bool trailing_crlf) const {
  int n = snprintf(dest, cap, "Authorization: Bearer %s", token);
  if (cf_id[0] && n < cap) {
    n += snprintf(dest + n, cap - n, "\r\nCF-Access-Client-Id: %s\r\nCF-Access-Client-Secret: %s", cf_id, cf_secret);
  }
  if (trailing_crlf && n < cap) n += snprintf(dest + n, cap - n, "\r\n");
  return n < cap ? n : cap - 1;
}
