#include "WsHealth.h"
#include "WsProtocol.h"

uint32_t WsHealth::backedOff(uint32_t ms, uint8_t restarts, uint32_t maxMs) {
  while (restarts-- && ms && ms < maxMs) ms = ms > maxMs / 2 ? maxMs : ms * 2;
  return ms;
}

void WsHealth::begin(uint32_t now) {
  _wifiUpMs = now;
  _lastKickMs = now;
  _lastWifiRestartMs = now;
  _kicks = 0;
  _reason = 0;
}

WsHealthAction WsHealth::check(uint32_t now, const WsHealthInputs& in) {
  if (in.wifiUp) {
    _wifiUpMs = now;
    _kicks = 0;
  }

  // A wedged task is a fault whatever else is going on.
  if (elapsed(now, in.loopBeatMs, _cfg.stallRebootMs)) { _reason = WS_RESET_GUARD_LOOP_STALL; return WS_HEALTH_REBOOT; }
  if (elapsed(now, in.linkBeatMs, _cfg.stallRebootMs)) { _reason = WS_RESET_GUARD_LINK_STALL; return WS_HEALTH_REBOOT; }

  // Let a running OTA download finish (it restarts the radio itself).
  if (in.otaBusy) return WS_HEALTH_OK;

  if (!in.wifiUp) {
    if (elapsed(now, _wifiUpMs, backedOff(_cfg.wifiRebootMs, in.linkRestarts, _cfg.maxRebootMs))) {
      _reason = WS_RESET_GUARD_NO_WIFI;
      return WS_HEALTH_REBOOT;
    }
    if (elapsed(now, _kicks ? _lastKickMs : _wifiUpMs, _cfg.kickMs)) {
      _lastKickMs = now;
      _kicks = _kicks % 3 + 1;
      if (_kicks < 3) return WS_HEALTH_KICK_WIFI;
      _lastWifiRestartMs = now;
      return WS_HEALTH_RESTART_WIFI;
    }
  }

  if (elapsed(now, in.serverHeardMs, backedOff(_cfg.serverRebootMs, in.linkRestarts, _cfg.maxRebootMs))) {
    _reason = WS_RESET_GUARD_NO_SERVER;
    return WS_HEALTH_REBOOT;
  }
  if (in.wifiUp && elapsed(now, in.serverHeardMs, _cfg.serverWifiMs) && elapsed(now, _lastWifiRestartMs, _cfg.serverWifiMs)) {
    _lastWifiRestartMs = now;
    return WS_HEALTH_RESTART_WIFI;
  }
  return WS_HEALTH_OK;
}

static uint32_t msLeft(uint32_t now, uint32_t since, uint32_t limit) {
  uint32_t gone = now - since;
  if (gone > 0x7FFFFFFFu) gone = 0;   // stamped by another task just after `now` was read
  return gone >= limit ? 0 : limit - gone;
}

uint32_t WsHealth::msUntilRestart(const WsHealthConfig& cfg, uint32_t now, const WsHealthInputs& in, uint32_t wifiUpMs) {
  uint32_t best = UINT32_MAX;
  if (in.otaBusy) return best;
  if (!in.wifiUp && cfg.wifiRebootMs) best = msLeft(now, wifiUpMs, backedOff(cfg.wifiRebootMs, in.linkRestarts, cfg.maxRebootMs));
  if (cfg.serverRebootMs) {
    uint32_t left = msLeft(now, in.serverHeardMs, backedOff(cfg.serverRebootMs, in.linkRestarts, cfg.maxRebootMs));
    if (left < best) best = left;
  }
  return best;
}
