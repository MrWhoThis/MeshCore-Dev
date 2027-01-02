#pragma once
// Keeps a remote WebSocket radio reachable without anyone pressing reset.
//
// A small task on core 0 checks, once a second, that WiFi is up, that the
// server has been heard from recently, and that the main loop and the link
// task are still running. WsHealth decides; this class acts: it kicks WiFi
// (WiFi.reconnect(), for when the core's auto-reconnect has given up) and,
// past the limits below, restarts the chip. Before restarting it records why
// in RTC memory, so the next HELLO's reset_reason says so.
//
// The task subscribes itself to the ESP-IDF task watchdog, so if core 0 wedges
// hard enough to stop it, the TWDT panics and restarts the chip instead.
//
// A restart loses the pushes still waiting in the replay ring (it lives in
// PSRAM), so the server-silent limit is long: a short server outage (a proxy
// redeploy) must not cost anything.

#include <stdint.h>
#include "WsHealth.h"

#ifndef WS_GUARD_KICK_MS
  #define WS_GUARD_KICK_MS          (2UL * 60UL * 1000UL)
#endif
#ifndef WS_GUARD_WIFI_REBOOT_MS
  #define WS_GUARD_WIFI_REBOOT_MS   (10UL * 60UL * 1000UL)
#endif
#ifndef WS_GUARD_SERVER_REBOOT_MS
  #define WS_GUARD_SERVER_REBOOT_MS (30UL * 60UL * 1000UL)   // 0 = never
#endif
#ifndef WS_GUARD_STALL_MS
  #define WS_GUARD_STALL_MS         (2UL * 60UL * 1000UL)
#endif

class WsOta;

class WsGuard {
public:
  // Reads and clears the reason the chip last reset (call once, early).
  static void captureResetReason();
  // WS_RESET_* for HELLO.
  static uint8_t resetReason() { return _reset_reason; }

  // Frames given up by guard restarts since the last other reset. The replay
  // ring is emptied by a restart, so nothing else records them.
  static uint32_t lostBefore() { return _lost_before; }
  // What lostBefore() should become if the guard restarts now: call from loop().
  static void setUndelivered(uint32_t frames) { _undelivered = frames; }

  // Milliseconds until the guard restarts the radio over its link, or
  // UINT32_MAX when that is not coming.
  static uint32_t msUntilRestart(bool wifi_up, bool ota_busy);

  // Starts the guard task.
  bool begin(const WsOta* ota);

  // Heartbeats, callable from any task.
  static void beatLoop();
  static void beatLink();
  static void heardServer();

private:
  static void taskEntry(void* arg);
  void run();
  static void restart(uint8_t reason);

  const WsOta* _ota = nullptr;
  static uint8_t _reset_reason;
  static uint32_t _lost_before;
  static volatile bool _running;
  static volatile uint32_t _loop_beat, _link_beat, _server_heard, _wifi_up, _undelivered;
};
