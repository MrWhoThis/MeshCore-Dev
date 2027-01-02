#include "WsGuard.h"
#include "WsOta.h"
#include "WsProtocol.h"
#include "WsStatus.h"
#include <Arduino.h>
#include <WiFi.h>
#include <esp_system.h>
#include <esp_task_wdt.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#ifdef WS_DEBUG_LOGGING
  #define GUARD_LOG(fmt, ...) Serial.printf("[ws-guard] " fmt "\n", ##__VA_ARGS__)
#else
  #define GUARD_LOG(...) do {} while (0)
#endif

#define GUARD_MAGIC 0x57534744u   // "WSGD"

// Survives esp_restart() (not power loss); cleared once read.
RTC_NOINIT_ATTR static uint32_t rtc_guard_magic;
RTC_NOINIT_ATTR static uint32_t rtc_guard_reason;
RTC_NOINIT_ATTR static uint32_t rtc_guard_link_restarts;
// What the display counts as lost: kept apart from the reason, because it must
// last until the saved ring has been dealt with, even if that boot crashes.
RTC_NOINIT_ATTR static uint32_t rtc_lost_magic;
RTC_NOINIT_ATTR static uint32_t rtc_lost;
RTC_NOINIT_ATTR static uint32_t rtc_held;

static const WsHealthConfig guard_cfg = { WS_GUARD_KICK_MS, WS_GUARD_WIFI_REBOOT_MS, WS_GUARD_SERVER_REBOOT_MS, WS_GUARD_STALL_MS,
                                          WS_GUARD_SERVER_WIFI_MS, WS_GUARD_MAX_REBOOT_MS };

uint8_t WsGuard::_reset_reason = WS_RESET_UNKNOWN;
volatile uint8_t WsGuard::_pending_reason = 0;
volatile uint8_t WsGuard::_link_restarts = 0;
volatile uint32_t WsGuard::_loop_beat = 0;
volatile uint32_t WsGuard::_link_beat = 0;
volatile uint32_t WsGuard::_server_heard = 0;
volatile uint32_t WsGuard::_wifi_up = 0;
volatile uint32_t WsGuard::_lost = 0;
volatile uint32_t WsGuard::_held = 0;
volatile bool WsGuard::_running = false;
uint32_t WsGuard::_lost_before = 0;

static const char* reasonName(uint8_t r) {
  switch (r) {
    case WS_RESET_POWER_ON:          return "power on";
    case WS_RESET_SOFTWARE:          return "software restart";
    case WS_RESET_PANIC:             return "panic";
    case WS_RESET_INT_WDT:           return "interrupt watchdog";
    case WS_RESET_TASK_WDT:          return "task watchdog";
    case WS_RESET_OTHER_WDT:         return "other watchdog";
    case WS_RESET_BROWNOUT:          return "brownout";
    case WS_RESET_DEEP_SLEEP:        return "deep sleep";
    case WS_RESET_EXTERNAL:          return "external reset";
    case WS_RESET_GUARD_NO_WIFI:     return "guard: no WiFi";
    case WS_RESET_GUARD_NO_SERVER:   return "guard: server silent";
    case WS_RESET_GUARD_LOOP_STALL:  return "guard: main loop stalled";
    case WS_RESET_GUARD_LINK_STALL:  return "guard: link task stalled";
    default:                         return "unknown";
  }
}

void WsGuard::captureResetReason() {
  esp_reset_reason_t r = esp_reset_reason();
  uint8_t out;
  switch (r) {
    case ESP_RST_POWERON:   out = WS_RESET_POWER_ON; break;
    case ESP_RST_SW:        out = WS_RESET_SOFTWARE; break;
    case ESP_RST_PANIC:     out = WS_RESET_PANIC; break;
    case ESP_RST_INT_WDT:   out = WS_RESET_INT_WDT; break;
    case ESP_RST_TASK_WDT:  out = WS_RESET_TASK_WDT; break;
    case ESP_RST_WDT:       out = WS_RESET_OTHER_WDT; break;
    case ESP_RST_BROWNOUT:  out = WS_RESET_BROWNOUT; break;
    case ESP_RST_DEEPSLEEP: out = WS_RESET_DEEP_SLEEP; break;
    case ESP_RST_EXT:       out = WS_RESET_EXTERNAL; break;
    default:                out = WS_RESET_UNKNOWN; break;
  }
  if (r == ESP_RST_SW && rtc_guard_magic == GUARD_MAGIC && rtc_guard_reason >= 0x10 && rtc_guard_reason <= 0xFF) {
    out = (uint8_t)rtc_guard_reason;
    _link_restarts = rtc_guard_link_restarts > 0xFF ? 0xFF : (uint8_t)rtc_guard_link_restarts;
  }
  rtc_guard_magic = 0;
  rtc_guard_reason = 0;
  rtc_guard_link_restarts = 0;
  _reset_reason = out;
  GUARD_LOG("last reset: %s (%u)", reasonName(out), (unsigned)out);
}

bool WsGuard::begin(const WsOta* ota) {
  _ota = ota;
  uint32_t now = millis();
  _loop_beat = _link_beat = _server_heard = _wifi_up = now;
  // core 0 with the link task, one priority above it so a spinning link task can't starve us
  _running = xTaskCreatePinnedToCore(taskEntry, "ws_guard", 6144, this, 3, nullptr, 0) == pdPASS;
  return _running;
}

void WsGuard::setUndelivered(uint32_t lost, uint32_t held) {
  _lost = lost;
  _held = held;
}

void WsGuard::settleLost(uint32_t restored) {
  bool ram_kept = _reset_reason != WS_RESET_POWER_ON && _reset_reason != WS_RESET_BROWNOUT;
  if (ram_kept && rtc_lost_magic == GUARD_MAGIC) {
    _lost_before = wsLostAfterRestart(rtc_lost, rtc_held, restored);
    if (_lost_before) GUARD_LOG("%u frames lost up to the last restart", (unsigned)_lost_before);
  }
  rtc_lost_magic = 0;
}

uint32_t WsGuard::msUntilRestart(bool wifi_up, bool ota_busy) {
  if (!_running) return UINT32_MAX;
  WsHealthInputs in = {};
  in.wifiUp = wifi_up;
  in.otaBusy = ota_busy;
  in.linkRestarts = _link_restarts;   // before _server_heard, as in run()
  in.serverHeardMs = _server_heard;
  uint32_t wifi_up_ms = _wifi_up;
  return WsHealth::msUntilRestart(guard_cfg, millis(), in, wifi_up_ms);
}

void WsGuard::beatLoop()    { _loop_beat = millis(); }
void WsGuard::beatLink()    { _link_beat = millis(); }
void WsGuard::heardServer() { _server_heard = millis(); _link_restarts = 0; }

void WsGuard::taskEntry(void* arg) {
  static_cast<WsGuard*>(arg)->run();
}

void WsGuard::run() {
  const WsHealthConfig& cfg = guard_cfg;
  WsHealth health(cfg);
  health.begin(millis());
  bool wdt = esp_task_wdt_add(nullptr) == ESP_OK;
  GUARD_LOG("started: kick WiFi after %lus, restart after %lus without WiFi, %lus without the server, %lus stalled%s",
            cfg.kickMs / 1000, cfg.wifiRebootMs / 1000, cfg.serverRebootMs / 1000, cfg.stallRebootMs / 1000,
            wdt ? "" : " (task watchdog unavailable)");

  for (;;) {
    if (wdt) esp_task_wdt_reset();
    vTaskDelay(pdMS_TO_TICKS(1000));

    WsHealthInputs in;
    in.wifiUp = WiFi.status() == WL_CONNECTED;
    if (in.wifiUp) _wifi_up = millis();
    in.otaBusy = _ota && _ota->busy();
    // Before _server_heard: heardServer() sets that first and then clears this, so a
    // cleared count is never paired with an old time (which would restart at once).
    in.linkRestarts = _link_restarts;
    in.serverHeardMs = _server_heard;
    in.loopBeatMs = _loop_beat;
    in.linkBeatMs = _link_beat;

    switch (health.check(millis(), in)) {
      case WS_HEALTH_KICK_WIFI:
        GUARD_LOG("WiFi down for a while (status %d), reconnecting", (int)WiFi.status());
        WiFi.reconnect();
        break;
      case WS_HEALTH_RESTART_WIFI:
        GUARD_LOG("link still down (WiFi status %d), restarting WiFi", (int)WiFi.status());
        restartWifi();
        break;
      case WS_HEALTH_REBOOT: {
        uint8_t reason = health.rebootReason();
        if (reason != WS_RESET_GUARD_LOOP_STALL) {
          // the main loop saves the replay ring and restarts; give it time
          GUARD_LOG("asking the main loop to save and restart");
          _pending_reason = reason;
          for (uint32_t since = millis(); millis() - since < WS_GUARD_SAVE_MS; ) {
            if (wdt) esp_task_wdt_reset();
            vTaskDelay(pdMS_TO_TICKS(500));
          }
          GUARD_LOG("no restart from the main loop");
        }
        restart(reason);
        break;
      }
      default:
        break;
    }
  }
}

// Short steps: this task is on the task watchdog. begin() without arguments
// reuses the network main.cpp joined at boot.
void WsGuard::restartWifi() {
  WiFi.disconnect();
  WiFi.mode(WIFI_OFF);   // not disconnect(true): that skips this if disconnecting fails
  vTaskDelay(pdMS_TO_TICKS(500));
  WiFi.mode(WIFI_STA);
  WiFi.begin();
}

void WsGuard::restart(uint8_t reason) {
  GUARD_LOG("restarting: %s", reasonName(reason));
  rtc_guard_magic = GUARD_MAGIC;
  rtc_guard_reason = reason;
  bool link = reason == WS_RESET_GUARD_NO_WIFI || reason == WS_RESET_GUARD_NO_SERVER;
  rtc_guard_link_restarts = link ? (uint32_t)_link_restarts + 1 : 0;
  rtc_lost = _lost;
  rtc_held = _held;
  rtc_lost_magic = GUARD_MAGIC;
#ifdef WS_DEBUG_LOGGING
  Serial.flush();
#endif
  vTaskDelay(pdMS_TO_TICKS(200));
  esp_restart();
}
