#pragma once
// The one screen of a WebSocket radio (ENABLE_WS_TRANSPORT): is the link to
// meshcore-api-proxy working, is data waiting or lost, is LoRa being heard.
// Included by UITask.cpp, which it replaces HomeScreen in.

#include <esp_timer.h>
#include <helpers/ws/WebSocketInterface.h>

class WsStatusScreen : public UIScreen {
  const WebSocketInterface* _ws;
  NodePrefs* _node_prefs;
  WsRateMeter _rate;
  uint32_t _rate_at = 0;
  uint16_t _batt_mv = 0;
  uint32_t _batt_at = 0;
  bool _batt_read = false;

  static uint32_t nowSecs() { return (uint32_t)(esp_timer_get_time() / 1000000LL); }   // millis() wraps after 49 days

  void drawBattery(DisplayDriver& display, uint32_t now, int dx, int y) {
    if (!_batt_read || now - _batt_at >= 30) {   // each reading blocks for 10 ms
      _batt_mv = board.getBattMilliVolts();
      _batt_at = now;
      _batt_read = true;
    }
    if (_batt_mv < 1000) return;   // no battery fitted
    int pct = ((int)_batt_mv - 3000) * 100 / (4200 - 3000);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    int x = display.width() - 29 - WS_SHIFT_X + dx;
    display.drawRect(x, y, 24, 10);
    display.fillRect(x + 24, y + 2, 3, 5);
    display.fillRect(x + 2, y + 2, pct * 20 / 100, 6);
  }

public:
  WsStatusScreen(const WebSocketInterface* ws, NodePrefs* node_prefs) : _ws(ws), _node_prefs(node_prefs) { }

  bool needsSetup() const { return _ws && _ws->setupIssue() != WS_SETUP_OK; }

  // Runs whether or not the display is lit, so the hourly rate stays right.
  void sampleRadio() {
    uint32_t now = nowSecs();
    if (now == _rate_at) return;
    _rate_at = now;
    _rate.update(radio_driver.getPacketsRecv(), now);
  }

  int render(DisplayDriver& display) override {
    WsStatus s;
    if (_ws) _ws->getStatus(&s);
    s.heardAny = _rate.heardAny();
    s.rateKnown = _rate.known();
    s.heardPerHour = _rate.perHour();
    s.heardAgoSecs = _rate.heardAgoSecs();

    WsStatusView v;
    wsStatusView(s, &v);

    int dx, dy;
    uint32_t now = nowSecs();
    wsStatusShift(now, &dx, &dy);
    int right = display.width() - WS_SHIFT_X + dx;   // a full row is 126 of the 128 pixels

    display.setTextSize(1);
    display.setColor(UIColor::title_txt);
    char name[sizeof(_node_prefs->node_name)];
    display.translateUTF8ToBlocks(name, _node_prefs->node_name, sizeof(name));
    display.drawTextEllipsized(dx, 2 + dy, 96, name);
    drawBattery(display, now, dx, dy);

    display.setColor(UIColor::primary_txt);
    display.setTextSize(2);
    display.drawTextLeftAlign(dx, 14 + dy, v.big);
    display.setTextSize(1);
    display.drawTextRightAlign(right, 18 + dy, v.time);
    for (int i = 0; i < WS_STATUS_ROWS; i++) {
      int y = 31 + i * 10 + dy;
      display.drawTextLeftAlign(dx, y, v.left[i]);
      display.drawTextRightAlign(right, y, v.right[i]);
    }
    return s.live && !s.replaying ? 2000 : 1000;
  }
};
