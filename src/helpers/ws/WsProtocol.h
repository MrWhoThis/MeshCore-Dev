#pragma once
// Radio <-> server WebSocket wire protocol v1.
// Spec: meshcore-api-proxy docs/ws-firmware-redesign.md (server: proxy/ws-envelope.js).
// One WebSocket binary message = one envelope: [type u8][body]. Integers are
// little-endian; strings are [len u8][utf8 bytes].

#include <stdint.h>
#include <string.h>

#define WS_PROTOCOL_VERSION 1

// envelope types
#define WS_T_HELLO       0x01  // dev->srv
#define WS_T_WELCOME     0x02  // srv->dev
#define WS_T_PUSH        0x03  // dev->srv  [seq u32][companion frame]
#define WS_T_CMD         0x04  // srv->dev  [companion frame]
#define WS_T_RESP        0x05  // dev->srv  [companion frame]
#define WS_T_ACK         0x06  // srv->dev  [seq u32]
#define WS_T_GAP         0x07  // dev->srv  [first_lost u32][count u32]
#define WS_T_PING        0x08  // either    [nonce u32]
#define WS_T_PONG        0x09  // either    [nonce u32]
#define WS_T_OTA_OFFER   0x0A  // srv->dev
#define WS_T_OTA_STATUS  0x0B  // dev->srv  [state u8][progress u8][detail str]

// HELLO capability bits
#define WS_CAP_PUSH_MESSAGES  (1u << 0)
#define WS_CAP_OTA            (1u << 1)
#define WS_CAP_RX_META        (1u << 2)
#define WS_CAP_SEND_AS        (1u << 3)

// OTA_STATUS states (and HELLO ota_result)
#define WS_OTA_NONE         0
#define WS_OTA_DOWNLOADING  1
#define WS_OTA_VERIFYING    2
#define WS_OTA_REBOOTING    3
#define WS_OTA_REJECTED     4
#define WS_OTA_FAILED       5
#define WS_OTA_CONFIRMED    6
#define WS_OTA_ROLLED_BACK  7

// HELLO reset_reason (optional trailing byte after ota_result; older servers
// ignore it). 1..9 mirror esp_reset_reason(); 0x10+ are restarts WsGuard chose.
#define WS_RESET_UNKNOWN           0
#define WS_RESET_POWER_ON          1
#define WS_RESET_SOFTWARE          2   // reboot command, OTA, or ESP.restart()
#define WS_RESET_PANIC             3   // exception / abort
#define WS_RESET_INT_WDT           4
#define WS_RESET_TASK_WDT          5
#define WS_RESET_OTHER_WDT         6
#define WS_RESET_BROWNOUT          7
#define WS_RESET_DEEP_SLEEP        8
#define WS_RESET_EXTERNAL          9   // reset pin / USB
#define WS_RESET_GUARD_NO_WIFI     0x10
#define WS_RESET_GUARD_NO_SERVER   0x11
#define WS_RESET_GUARD_LOOP_STALL  0x12
#define WS_RESET_GUARD_LINK_STALL  0x13

// Companion protocol: is `reply` the last frame of the answer to `cmd`? Only
// GET_CONTACTS streams (CONTACTS_START, CONTACT..., END_OF_CONTACTS). For
// GET_CONTACT_BY_KEY a single CONTACT is the whole answer.
#define CP_CMD_GET_CONTACTS        4
#define CP_RESP_CONTACTS_START     2
#define CP_RESP_CONTACT            3
static inline bool ws_is_final_reply(uint8_t cmd, uint8_t reply) {
  return cmd != CP_CMD_GET_CONTACTS || (reply != CP_RESP_CONTACTS_START && reply != CP_RESP_CONTACT);
}

// largest envelope either side sends (OTA_OFFER: 1 + 256 + 4 + 32 + 64 + 256)
#define WS_MAX_ENVELOPE  640

static inline void ws_put_u32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}
static inline uint32_t ws_get_u32(const uint8_t* p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
// writes [len u8][bytes], truncating at 255; returns bytes written
static inline int ws_put_str(uint8_t* p, const char* s) {
  size_t n = s ? strlen(s) : 0;
  if (n > 255) n = 255;
  p[0] = (uint8_t)n;
  if (n) memcpy(p + 1, s, n);
  return 1 + (int)n;
}
// reads a string into dest (NUL-terminated, truncated to cap-1). Returns bytes
// consumed, or -1 if the buffer is too short.
static inline int ws_get_str(const uint8_t* p, int avail, char* dest, int cap) {
  if (avail < 1) return -1;
  int n = p[0];
  if (avail < 1 + n) return -1;
  int c = n < cap - 1 ? n : cap - 1;
  memcpy(dest, p + 1, c);
  dest[c] = 0;
  return 1 + n;
}
