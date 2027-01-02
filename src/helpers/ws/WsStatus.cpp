#include "WsStatus.h"
#include "WsProtocol.h"
#include <stdio.h>
#include <string.h>

#define STARTING_SECS 30   // after boot, not being connected yet is not a fault

uint32_t wsLostAfterRestart(uint32_t lost, uint32_t held, uint32_t restored) {
  return lost + (held > restored ? held - restored : 0);
}

void wsFormatDuration(char* dest, size_t cap, uint32_t secs) {
  uint32_t mins = secs / 60, hours = secs / 3600, days = secs / 86400;
  if (secs < 60)       snprintf(dest, cap, "%us", (unsigned)secs);
  else if (mins < 60)  snprintf(dest, cap, "%um", (unsigned)mins);
  else if (hours < 10) snprintf(dest, cap, "%uh%02um", (unsigned)hours, (unsigned)(mins % 60));
  else if (hours < 24) snprintf(dest, cap, "%uh", (unsigned)hours);
  else if (days < 10)  snprintf(dest, cap, "%ud%02uh", (unsigned)days, (unsigned)(hours % 24));
  else                 snprintf(dest, cap, "%ud", (unsigned)(days > 9999 ? 9999 : days));
}

void wsFormatCount(char* dest, size_t cap, uint32_t n) {
  if (n < 1000) { snprintf(dest, cap, "%u", (unsigned)n); return; }
  uint32_t k = n / 1000 + (n % 1000 ? 1 : 0);
  snprintf(dest, cap, "%uk", (unsigned)(k > 999 ? 999 : k));
}

const char* wsResetReasonShort(uint8_t r) {
  switch (r) {
    case WS_RESET_POWER_ON:         return "power";
    case WS_RESET_SOFTWARE:         return "software";
    case WS_RESET_PANIC:            return "crash";
    case WS_RESET_INT_WDT:
    case WS_RESET_TASK_WDT:
    case WS_RESET_OTHER_WDT:        return "watchdog";
    case WS_RESET_BROWNOUT:         return "brownout";
    case WS_RESET_DEEP_SLEEP:       return "sleep";
    case WS_RESET_EXTERNAL:         return "reset";
    case WS_RESET_GUARD_NO_WIFI:    return "no wifi";
    case WS_RESET_GUARD_NO_SERVER:  return "no proxy";
    case WS_RESET_GUARD_LOOP_STALL: return "mainloop";
    case WS_RESET_GUARD_LINK_STALL: return "linktask";
    default:                        return "unknown";
  }
}

static void setupView(WsSetupIssue issue, WsStatusView* v) {
  const char* what = "";
  const char* command = nullptr;
  switch (issue) {
    case WS_SETUP_WIFI_OFF:  what = "WiFi is turned off";   command = "set wifi.enabled 1"; break;
    case WS_SETUP_NO_SSID:   what = "WiFi name not set";    command = "set wifi.ssid <name>"; break;
    case WS_SETUP_BAD_URL:   what = "Proxy URL not valid";  command = "set ws.url <url>"; break;
    case WS_SETUP_NO_TOKEN:  what = "Proxy token not set";  command = "set ws.token <token>"; break;
    case WS_SETUP_NO_MEMORY: what = "Buffer memory failed"; break;
    case WS_SETUP_NO_TASK:   what = "Link task failed";     break;
    default: break;
  }
  strcpy(v->big, command ? "SETUP" : "FAILED");
  snprintf(v->left[0], sizeof(v->left[0]), "%s", what);
  if (command) {
    strcpy(v->left[1], "USB serial 115200:");
    snprintf(v->left[2], sizeof(v->left[2]), "%s", command);
  } else {
    strcpy(v->left[1], "Proxy link is off");
  }
}

void wsStatusView(const WsStatus& s, WsStatusView* v) {
  memset(v, 0, sizeof(*v));
  if (s.setupIssue != WS_SETUP_OK) { setupView(s.setupIssue, v); return; }

  char a[8];
  if (s.live && s.replaying) {
    snprintf(v->big, sizeof(v->big), "REPLAY %u%%", (unsigned)(s.replayPct > 99 ? 99 : s.replayPct));
  } else {
    bool starting = !s.everLive && s.stateSecs < STARTING_SECS;
    strcpy(v->big, s.live ? "LIVE" : starting ? "STARTING" : !s.wifiUp ? "NO WIFI" : "NO PROXY");
    wsFormatDuration(v->time, sizeof(v->time), s.stateSecs);
  }

  wsFormatCount(a, sizeof(a), s.waiting);
  snprintf(v->left[0], sizeof(v->left[0]), "Waiting %s", a);
  wsFormatCount(a, sizeof(a), s.lost);
  snprintf(v->right[0], sizeof(v->right[0]), "Lost %s", a);

  if (!s.heardAny) {
    strcpy(v->left[1], "Heard nothing yet");
  } else {
    if (s.rateKnown) {
      wsFormatCount(a, sizeof(a), s.heardPerHour < 99000 ? s.heardPerHour : 99000);   // keeps the row to 21 columns
      snprintf(v->left[1], sizeof(v->left[1]), "Heard %s/h", a);
    } else {
      strcpy(v->left[1], "Heard --");
    }
    wsFormatDuration(a, sizeof(a), s.heardAgoSecs);
    snprintf(v->right[1], sizeof(v->right[1]), "%s ago", a);
  }

  if (s.otaBusy) {
    strcpy(v->left[2], "Updating, keep power");
  } else if (!s.live && s.restartInSecs != WS_NO_RESTART) {
    wsFormatDuration(a, sizeof(a), s.restartInSecs);
    snprintf(v->left[2], sizeof(v->left[2]), "Restarts in %s", a);
  } else {
    wsFormatDuration(a, sizeof(a), s.uptimeSecs);
    snprintf(v->left[2], sizeof(v->left[2]), "Up %s", a);
    snprintf(v->right[2], sizeof(v->right[2]), "Rst %s", wsResetReasonShort(s.resetReason));
  }
}

void wsStatusShift(uint32_t secs, int* dx, int* dy) {
  uint32_t step = secs / 60;
  *dy = step % (WS_SHIFT_Y + 1);
  *dx = step / (WS_SHIFT_Y + 1) % (WS_SHIFT_X + 1);
}

void WsRateMeter::update(uint32_t total, uint32_t now) {
  if (!_started) {
    _started = true;
    _start = now;
    _last_total = 0;
  }
  uint32_t bucket = (now - _start) / BUCKET_SECS;
  uint32_t steps = bucket - _bucket;
  for (uint32_t i = 1; i <= steps && i <= (uint32_t)BUCKETS; i++) _count[(_bucket + i) % BUCKETS] = 0;
  _bucket = bucket;
  _now = now;

  if (total < _last_total) _last_total = 0;   // the radio's counters were reset
  if (total != _last_total) {
    _count[_bucket % BUCKETS] += total - _last_total;
    _last_total = total;
    _last_heard = now;
    _heard = true;
  }
}

uint32_t WsRateMeter::perHour() const {
  uint32_t sum = 0;
  for (int i = 0; i < BUCKETS; i++) sum += _count[i];
  uint32_t run = _now - _start;
  uint32_t window = (BUCKETS - 1) * BUCKET_SECS + run % BUCKET_SECS;   // what the buckets cover
  if (run < window) window = run;
  return window ? (uint32_t)((uint64_t)sum * 3600 / window) : 0;
}
