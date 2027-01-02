#pragma once
// What the OLED status screen of a WebSocket radio says. Pure logic (no
// Arduino), so the native tests can check every line against the 21-column
// display. WebSocketInterface::getStatus() fills WsStatus; WsStatusScreen
// (ui/companion-new) draws the result.

#include <stdint.h>
#include <stddef.h>

#define WS_NO_RESTART 0xFFFFFFFFu   // WsStatus::restartInSecs when no restart is due

enum WsSetupIssue : uint8_t {
  WS_SETUP_OK = 0,
  WS_SETUP_WIFI_OFF,
  WS_SETUP_NO_SSID,
  WS_SETUP_BAD_URL,      // server URL missing or unparsable
  WS_SETUP_NO_TOKEN,
  WS_SETUP_NO_MEMORY,    // replay ring could not be allocated
  WS_SETUP_NO_TASK,      // link task could not be started
};

struct WsStatus {
  WsSetupIssue setupIssue = WS_SETUP_OK;
  bool wifiUp = false;
  bool live = false;              // WELCOME received
  bool everLive = false;
  bool replaying = false;
  bool otaBusy = false;
  uint8_t replayPct = 0;
  uint8_t resetReason = 0;        // WS_RESET_*
  uint32_t stateSecs = 0;         // since the link last went live or down (or boot)
  uint32_t waiting = 0;           // frames the server has not acked
  uint32_t lost = 0;              // frames dropped by overflow or a guard restart
  uint32_t restartInSecs = WS_NO_RESTART;
  uint32_t uptimeSecs = 0;
  // LoRa side, from WsRateMeter
  bool heardAny = false;
  bool rateKnown = false;
  uint32_t heardPerHour = 0;
  uint32_t heardAgoSecs = 0;
};

// One size 2 line with a short time beside it, then three size 1 lines.
#define WS_STATUS_ROWS 3
#define WS_STATUS_COLS 21
struct WsStatusView {
  char big[11];
  char time[6];
  char left[WS_STATUS_ROWS][WS_STATUS_COLS + 1];
  char right[WS_STATUS_ROWS][WS_STATUS_COLS + 1];
};

// Frames lost after a guard restart: those lost before it, plus those the ring
// held that were not restored (not saved, cut off, or a damaged snapshot).
uint32_t wsLostAfterRestart(uint32_t lost, uint32_t held, uint32_t restored);

void wsStatusView(const WsStatus& s, WsStatusView* v);

// Moves the whole screen by a few pixels every minute, so that an OLED does not
// wear in one place. Steps through every offset of 0..WS_SHIFT_X by 0..WS_SHIFT_Y.
#define WS_SHIFT_X 2
#define WS_SHIFT_Y 5
void wsStatusShift(uint32_t secs, int* dx, int* dy);

// "45s", "12m", "4h12m", "12h", "3d04h", "123d": five characters at most.
void wsFormatDuration(char* dest, size_t cap, uint32_t secs);
// 0..999 as is, then thousands rounded up ("8k"): four characters at most.
void wsFormatCount(char* dest, size_t cap, uint32_t n);
// At most eight characters.
const char* wsResetReasonShort(uint8_t reason);

// Packets per hour from a running total, over the last 50 to 60 minutes.
class WsRateMeter {
  static const int BUCKETS = 6;
  static const uint32_t BUCKET_SECS = 600;
  uint32_t _count[BUCKETS] = {0};
  uint32_t _bucket = 0;          // number of the bucket being filled
  uint32_t _start = 0;
  uint32_t _last_total = 0;
  uint32_t _last_heard = 0;
  uint32_t _now = 0;
  bool _started = false;
  bool _heard = false;

public:
  // total: packets received so far. Call every second or so.
  void update(uint32_t total, uint32_t now_secs);
  // False for the first ten minutes, when the figure would mislead.
  bool known() const { return _started && _now - _start >= BUCKET_SECS; }
  uint32_t perHour() const;
  bool heardAny() const { return _heard; }
  uint32_t heardAgoSecs() const { return _now - _last_heard; }
};
