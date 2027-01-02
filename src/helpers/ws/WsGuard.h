#pragma once
// Keeps a remote WebSocket radio reachable without anyone pressing reset.
//
// A small task on core 0 checks, once a second, that WiFi is up, that the
// server has been heard from recently, and that the main loop and the link
// task are still running. WsHealth decides; this class acts: it kicks WiFi
// (WiFi.reconnect(), for when the core's auto-reconnect has given up), stops
// and starts the WiFi stack and, past the limits below, restarts the chip.
// Before restarting it records why in RTC memory, so the next HELLO's
// reset_reason says so.
//
// The task subscribes itself to the ESP-IDF task watchdog, so if core 0 wedges
// hard enough to stop it, the TWDT panics and restarts the chip instead.
//
// The replay ring lives in PSRAM and does not survive a restart, so unless the
// main loop itself is stuck, the guard asks it to save the ring to flash and
// restart (restartRequested()). It restarts anyway if that takes longer than
// WS_GUARD_SAVE_MS.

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

// server silent this long: stop and start the WiFi stack (0 = never)
#ifndef WS_GUARD_SERVER_WIFI_MS
  #define WS_GUARD_SERVER_WIFI_MS   (12UL * 60UL * 1000UL)
#endif
// the wait before a link restart doubles each time up to this
#ifndef WS_GUARD_MAX_REBOOT_MS
  #define WS_GUARD_MAX_REBOOT_MS    (4UL * 60UL * 60UL * 1000UL)
#endif
#ifndef WS_GUARD_SAVE_MS
  #define WS_GUARD_SAVE_MS          (2UL * 60UL * 1000UL)
#endif

class WsOta;

class WsGuard {
public:
  // Reads and clears the reason the chip last reset (call once, early).
  static void captureResetReason();
  // WS_RESET_* for HELLO.
  static uint8_t resetReason() { return _reset_reason; }

  // For the display: frames lost before this boot. Carried over guard restarts
  // in RTC memory; 0 after any other reset, whose losses nobody can count.
  static uint32_t lostBefore() { return _lost_before; }
  // What a guard restart would leave behind: frames already lost, and frames
  // held in the ring. Call from loop().
  static void setUndelivered(uint32_t lost, uint32_t held);
  // Call once per boot, when the saved ring has been restored or given up:
  // whatever was held and did not come back is lost.
  static void settleLost(uint32_t restored);

  // Milliseconds until the guard restarts the radio over its link, or
  // UINT32_MAX when that is not coming.
  static uint32_t msUntilRestart(bool wifi_up, bool ota_busy);

  // Starts the guard task.
  bool begin(const WsOta* ota);

  // Heartbeats, callable from any task.
  static void beatLoop();
  static void beatLink();
  static void heardServer();

  // True once the guard has decided to restart: the main loop should save what
  // it wants to keep and call restartNow().
  static bool restartRequested() { return _pending_reason != 0; }
  static void restartNow() { restart(_pending_reason); }

private:
  static void taskEntry(void* arg);
  void run();
  static void restart(uint8_t reason);
  static void restartWifi();

  const WsOta* _ota = nullptr;
  static uint8_t _reset_reason;
  static uint32_t _lost_before;
  static volatile bool _running;
  static volatile uint8_t _pending_reason;
  static volatile uint8_t _link_restarts;   // in a row, without hearing the server
  static volatile uint32_t _loop_beat, _link_beat, _server_heard, _wifi_up, _lost, _held;
};
