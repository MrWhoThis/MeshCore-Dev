#pragma once
// Over-the-air updates for the WebSocket transport.
//
//  * The server sends OTA_OFFER {version, size, sha256, signature, url}.
//  * A separate task downloads https://<server>/<url> with the same auth
//    headers, resuming with Range after a dropped connection, writing to the
//    inactive OTA slot and hashing as it goes.
//  * Size, SHA-256 and the ed25519 signature over the SHA-256 (public key
//    compiled in as WS_OTA_PUBKEY) are checked BEFORE the boot partition is
//    switched. No WS_OTA_PUBKEY = every offer is rejected.
//  * The new image boots "pending verify" (bootloader app rollback). It is
//    marked valid only once the server answers HELLO with WELCOME; a crash,
//    watchdog reset, or no WELCOME within WS_OTA_CONFIRM_MS boots the
//    previous slot. The next HELLO reports confirmed / rolled back.

#include <stdint.h>
#include <stddef.h>
#include "WsSettings.h"

#ifndef WS_OTA_PUBKEY
  #define WS_OTA_PUBKEY ""      // 64 hex chars (32-byte ed25519 public key)
#endif
#ifndef WS_OTA_CONFIRM_MS
  #define WS_OTA_CONFIRM_MS (5UL * 60UL * 1000UL)
#endif

struct WsOtaOffer {
  char version[32];
  uint32_t size;
  uint8_t sha256[32];
  uint8_t signature[64];
  char url[160];
};

struct WsOtaStatus {
  uint8_t state;
  uint8_t progress;
  char detail[48];
};

class WsOta {
public:
  // Call once at boot, before the transport sends HELLO. Determines whether
  // this boot is a pending-verify image or the result of a rollback.
  void begin(const WsSettings* settings);

  // ota_result for HELLO: WS_OTA_NONE, or WS_OTA_ROLLED_BACK once after a rollback.
  uint8_t helloResult() const { return _hello_result; }

  // Server said WELCOME: confirm a pending-verify image.
  void onWelcome();

  // Start an update in the background. Ignored while one is running.
  void start(const WsOtaOffer& offer);

  // Rollback deadline for an unconfirmed image; call from loop().
  void loop();

  // Pops the next status report for the server. Returns false if none.
  bool pollStatus(WsOtaStatus* out);

  bool busy() const { return _busy; }

  // Milliseconds until an unconfirmed image is rolled back, UINT32_MAX if this
  // image is not pending verification. Main loop only.
  uint32_t msUntilRollback() const;

private:
  static void taskEntry(void* arg);
  void run();
  void report(uint8_t state, uint8_t progress, const char* detail = "");
  bool fetchRange(uint32_t from, uint32_t total, void* ota_handle, void* sha_ctx, uint32_t* written);

  const WsSettings* _settings = nullptr;
  void* _status_q = nullptr;  // QueueHandle_t
  WsOtaOffer _offer;
  volatile bool _busy = false;
  bool _pending_verify = false;
  uint8_t _hello_result = 0;
  unsigned long _boot_ms = 0;
};
