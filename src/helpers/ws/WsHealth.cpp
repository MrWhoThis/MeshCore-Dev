#include "WsHealth.h"
#include "WsProtocol.h"

void WsHealth::begin(uint32_t now) {
  _wifiUpMs = now;
  _lastKickMs = now;
  _kicked = false;
  _reason = 0;
}

WsHealthAction WsHealth::check(uint32_t now, const WsHealthInputs& in) {
  if (in.wifiUp) {
    _wifiUpMs = now;
    _kicked = false;
  }

  // A wedged task is a fault whatever else is going on.
  if (elapsed(now, in.loopBeatMs, _cfg.stallRebootMs)) { _reason = WS_RESET_GUARD_LOOP_STALL; return WS_HEALTH_REBOOT; }
  if (elapsed(now, in.linkBeatMs, _cfg.stallRebootMs)) { _reason = WS_RESET_GUARD_LINK_STALL; return WS_HEALTH_REBOOT; }

  // Let a running OTA download finish (it restarts the radio itself).
  if (in.otaBusy) return WS_HEALTH_OK;

  if (!in.wifiUp) {
    if (elapsed(now, _wifiUpMs, _cfg.wifiRebootMs)) { _reason = WS_RESET_GUARD_NO_WIFI; return WS_HEALTH_REBOOT; }
    uint32_t since = _kicked ? _lastKickMs : _wifiUpMs;
    if (elapsed(now, since, _cfg.kickMs)) {
      _kicked = true;
      _lastKickMs = now;
      return WS_HEALTH_KICK_WIFI;
    }
  }

  if (elapsed(now, in.serverHeardMs, _cfg.serverRebootMs)) { _reason = WS_RESET_GUARD_NO_SERVER; return WS_HEALTH_REBOOT; }
  return WS_HEALTH_OK;
}
