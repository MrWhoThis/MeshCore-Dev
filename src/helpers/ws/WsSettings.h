#pragma once
// Connection settings for the WebSocket transport, stored in NVS (namespace
// "ws") with build-flag defaults. A captive-portal provisioning flow will
// write these later; until then set them at build time (WS_SERVER_URL etc.)
// or via WsSettings::save().

#include <stdint.h>

#ifndef WS_SERVER_URL
  #define WS_SERVER_URL ""            // e.g. "wss://radio.example.com/radio"
#endif
#ifndef WS_DEVICE_TOKEN
  #define WS_DEVICE_TOKEN ""          // matches the proxy's WS_DEVICE_TOKEN
#endif
#ifndef WS_CF_ACCESS_ID
  #define WS_CF_ACCESS_ID ""          // Cloudflare Access service token id (optional)
#endif
#ifndef WS_CF_ACCESS_SECRET
  #define WS_CF_ACCESS_SECRET ""
#endif

struct WsSettings {
  char url[160];
  char token[96];
  char cf_id[96];
  char cf_secret[96];

  // parsed from url
  bool secure;
  char host[96];
  uint16_t port;
  char path[64];

  void load();   // NVS values, falling back to the build-flag defaults
  bool save();   // persists url/token/cf_id/cf_secret
  bool parseUrl();   // fills secure/host/port/path; false if url is invalid
  bool isConfigured() const { return url[0] && token[0]; }

  // "Authorization: Bearer ...\r\nCF-Access-Client-Id: ...\r\n..." without the
  // trailing CRLF (the WebSocket library appends it). Returns length.
  int buildHeaders(char* dest, int cap, bool trailing_crlf) const;
};
