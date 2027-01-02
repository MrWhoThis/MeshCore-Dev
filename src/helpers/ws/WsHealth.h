#pragma once
// Decides when the WebSocket transport should kick WiFi or restart the radio.
// Pure logic (no Arduino/FreeRTOS), driven by WsGuard on the device and by the
// native unit tests. All times are millis()-style uint32 and wrap safely.
//
// A remote radio that is up but unreachable is useless and nobody is there to
// press reset, so after long enough without its link it restarts itself:
//
//  * WiFi down          kick (reconnect) every kickMs, every third time restart the WiFi
//                       stack instead; restart the radio after wifiRebootMs
//  * server silent      restart the WiFi stack every serverWifiMs, for WiFi that claims to
//                       be up but carries nothing; restart the radio after serverRebootMs
//                       (0 = never)
//  * main loop stalled  restart after stallRebootMs
//  * link task stalled  restart after stallRebootMs
//
// "Server silent" counts from the last envelope the server sent us, so it also
// catches a link that looks connected but carries nothing. Nothing restarts
// link-related while an OTA download is running (that task has its own timeouts and
// restarts the radio itself when it finishes).

//
// Each link restart that did not bring the server back doubles the wait before
// the next one, up to maxRebootMs: if the WiFi or the server is simply gone,
// restarting again soon won't help and only wears the flash the replay ring is
// saved to.

#include <stdint.h>

struct WsHealthConfig {
  uint32_t kickMs;          // WiFi down this long: kick it (then again every kickMs)
  uint32_t wifiRebootMs;    // WiFi down this long: restart
  uint32_t serverRebootMs;  // nothing from the server this long: restart (0 = off)
  uint32_t stallRebootMs;   // main loop or link task stopped this long: restart
  uint32_t serverWifiMs;    // server silent this long: restart the WiFi stack (then again every serverWifiMs; 0 = off)
  uint32_t maxRebootMs;     // longest wait the doubling can reach (0 = no doubling)
};

struct WsHealthInputs {
  bool wifiUp;              // station associated and has an IP
  bool otaBusy;             // OTA download running
  uint32_t serverHeardMs;   // last envelope from the server (boot time until the first)
  uint32_t loopBeatMs;      // last pass of the main loop
  uint32_t linkBeatMs;      // last pass of the link task
  uint8_t linkRestarts = 0; // link restarts in a row without hearing the server since
};

enum WsHealthAction : uint8_t {
  WS_HEALTH_OK = 0,
  WS_HEALTH_KICK_WIFI,
  WS_HEALTH_RESTART_WIFI,   // stop and start the WiFi stack
  WS_HEALTH_REBOOT,         // reason in WsHealth::rebootReason()
};

class WsHealth {
public:
  explicit WsHealth(const WsHealthConfig& cfg) : _cfg(cfg) {}

  // Call once at boot. WiFi counts as "last up" at boot, so the first kick
  // comes kickMs after boot if it never joins.
  void begin(uint32_t now);

  // Call every second or so. Returns what to do now.
  WsHealthAction check(uint32_t now, const WsHealthInputs& in);

  // Milliseconds until a link-related restart if nothing improves, or
  // UINT32_MAX when none is due. wifiUpMs: when WiFi was last up.
  static uint32_t msUntilRestart(const WsHealthConfig& cfg, uint32_t now, const WsHealthInputs& in, uint32_t wifiUpMs);

  // WS_RESET_GUARD_* (WsProtocol.h) for the last WS_HEALTH_REBOOT.
  uint8_t rebootReason() const { return _reason; }

  // `ms` after `restarts` unsuccessful link restarts.
  static uint32_t backedOff(uint32_t ms, uint8_t restarts, uint32_t maxMs);

private:
  static bool elapsed(uint32_t now, uint32_t since, uint32_t ms) { return ms && (uint32_t)(now - since) >= ms; }

  WsHealthConfig _cfg;
  uint32_t _wifiUpMs = 0;
  uint32_t _lastKickMs = 0;
  uint32_t _lastWifiRestartMs = 0;
  uint8_t _kicks = 0;       // since WiFi was last up
  uint8_t _reason = 0;
};
