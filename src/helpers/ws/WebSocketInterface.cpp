#include "WebSocketInterface.h"
#include <Arduino.h>
#include <WiFi.h>
#include <esp_random.h>
#include <esp_timer.h>
#include <SPIFFS.h>

#ifdef WS_DEBUG_LOGGING
  #define WSI_LOG(fmt, ...) Serial.printf("[ws] " fmt "\n", ##__VA_ARGS__)
#else
  #define WSI_LOG(...) do {} while (0)
#endif

// companion protocol codes this class needs to recognise
#define CP_CMD_SYNC_NEXT_MESSAGE   10
#define CP_RESP_CONTACT_MSG_RECV   7
#define CP_RESP_CHANNEL_MSG_RECV   8
#define CP_RESP_CONTACT_MSG_RECV3  16
#define CP_RESP_CHANNEL_MSG_RECV3  17
#define CP_PUSH_THRESHOLD          0x80
#define CP_PUSH_MSG_WAITING        0x83

#define PING_INTERVAL_MS     25000UL
#define IDLE_TIMEOUT_MS      75000UL
#define INFLIGHT_TIMEOUT_MS  20000UL
#define PUMP_BUDGET          16
#define REPLAY_SHOW_MIN      16     // smaller backlogs clear too fast to call a replay
#define WRITE_BUSY_BYTES     (4 * 1024)   // back-pressure for streamed replies (GET_CONTACTS)

// Replay ring saved across a guard restart (SPIFFS is mounted by main.cpp
// before begin()).
#define RING_FILE            "/ws_ring"
#define RING_FILE_MARGIN     (256 * 1024)   // flash left free for contacts, prefs and SPIFFS itself

// Collects small writes into flash-page-sized ones.
class FileSink : public WsByteSink {
  File& _f;
  uint8_t _buf[256];
  size_t _n = 0;
public:
  explicit FileSink(File& f) : _f(f) {}
  bool flush() {
    bool ok = _f.write(_buf, _n) == _n;
    _n = 0;
    return ok;
  }
  bool write(const uint8_t* data, size_t len) override {
    while (len) {
      size_t c = sizeof(_buf) - _n < len ? sizeof(_buf) - _n : len;
      memcpy(_buf + _n, data, c);
      _n += c; data += c; len -= c;
      if (_n == sizeof(_buf) && !flush()) return false;
    }
    return true;
  }
};

class FileSource : public WsByteSource {
  File& _f;
public:
  explicit FileSource(File& f) : _f(f) {}
  bool read(uint8_t* dest, size_t len) override { return _f.read(dest, len) == len; }
};

static bool isMessageCode(uint8_t c) {
  return c == CP_RESP_CONTACT_MSG_RECV || c == CP_RESP_CHANNEL_MSG_RECV ||
         c == CP_RESP_CONTACT_MSG_RECV3 || c == CP_RESP_CHANNEL_MSG_RECV3;
}

bool WebSocketInterface::begin(const uint8_t* pubkey, TimeCallback on_server_time) {
  memcpy(_pubkey, pubkey, 32);
  _on_time = on_server_time;
  WsGuard::captureResetReason();

  _settings.load();
  if (!_settings.isConfigured() || !_settings.parseUrl()) {
    WSI_LOG("not configured (WS_SERVER_URL / WS_DEVICE_TOKEN) — transport disabled");
    return fail(_settings.parseUrl() ? WS_SETUP_NO_TOKEN : WS_SETUP_BAD_URL);
  }
  if (!_ring.begin(WS_RING_SLOTS)) {
    WSI_LOG("could not allocate replay ring");
    return fail(WS_SETUP_NO_MEMORY);
  }
  if (!restoreRing()) {
    do { _boot_id = esp_random(); } while (_boot_id == 0);
  }
  WsGuard::settleLost(_ring.count());
  _ota.begin(&_settings);
  if (!_link.begin(&_settings)) {
    WSI_LOG("could not start link task");
    return fail(WS_SETUP_NO_TASK);
  }
  if (!_guard.begin(&_ota)) WSI_LOG("could not start guard task");
  WSI_LOG("boot %08x, ring %u slots, server %s", (unsigned)_boot_id, (unsigned)_ring.capacity(), _settings.url);
  _ready = true;
  return true;
}

bool WebSocketInterface::isWriteBusy() const {
  return _ready && _live && _link.outboundFree() < WRITE_BUSY_BYTES;
}

// --- MyMesh -> server ---

size_t WebSocketInterface::writeFrame(const uint8_t src[], size_t len) {
  if (!_ready || len == 0) return len;
  uint8_t code = src[0];

  // The reply to our own SYNC_NEXT_MESSAGE (written synchronously while
  // MyMesh handles it): a message becomes a PUSH; NO_MORE ends the drain.
  if (_sync_injected && code < CP_PUSH_THRESHOLD) {
    _sync_injected = false;
    if (isMessageCode(code)) {
      pushSequenced(src, len);
      _sync_wanted = true;   // there may be more
    }
    return len;
  }

  if (code == CP_PUSH_MSG_WAITING) {   // we deliver messages ourselves
    _sync_wanted = true;
    return len;
  }

  if (code >= CP_PUSH_THRESHOLD) {
    pushSequenced(src, len);
    return len;
  }

  // reply to a server command
  if (_server_inflight && ws_is_final_reply(_inflight_cmd, code)) {
    _server_inflight = false;
  }
  if (_live) {
    uint8_t env[1 + MAX_FRAME_SIZE];
    if (len > MAX_FRAME_SIZE) len = MAX_FRAME_SIZE;
    env[0] = WS_T_RESP;
    memcpy(env + 1, src, len);
    if (!sendEnvelope(env, 1 + len)) WSI_LOG("outbound full, RESP 0x%02x dropped", code);
  }
  return len;
}

void WebSocketInterface::pushSequenced(const uint8_t* frame, size_t len) {
  uint32_t dropped = 0;
  _ring.push(frame, len, &dropped);
  if (dropped) {
    if (_gap_count == 0) _gap_first = dropped;
    _gap_count++;
    _overflowed++;
    if (_send_cursor < _ring.oldestSeq()) _send_cursor = _ring.oldestSeq();
  }
  if (_live) { flushGap(); pump(4); }
}

// --- server -> MyMesh ---

size_t WebSocketInterface::checkRecvFrame(uint8_t dest[]) {
  if (!_ready) return 0;

  // Move queued messages into the ring, but never interleave with a server
  // command whose reply MyMesh may still be streaming.
  if (_sync_wanted && !_server_inflight && !_sync_injected) {
    _sync_wanted = false;
    _sync_injected = true;
    dest[0] = CP_CMD_SYNC_NEXT_MESSAGE;
    return 1;
  }
  // MyMesh answers SYNC synchronously; if it somehow didn't, don't wedge.
  _sync_injected = false;

  if (_cmd_count > 0 && !_server_inflight) {
    CmdSlot& c = _cmds[_cmd_head];
    size_t n = c.len;
    memcpy(dest, c.data, n);
    _cmd_head = (_cmd_head + 1) % CMD_FIFO;
    _cmd_count--;
    _server_inflight = true;
    _inflight_cmd = c.data[0];
    _inflight_since = millis();
    return n;
  }
  return 0;
}

// --- main-loop work ---

void WebSocketInterface::loop() {
  if (!_ready) return;
  WsGuard::beatLoop();
  WsGuard::setUndelivered(WsGuard::lostBefore() + _overflowed, _ring.count());
  if (WsGuard::restartRequested()) {
    saveRing();
    WsGuard::restartNow();   // does not return, so no push can follow the snapshot
  }

  uint8_t item[WS_MAX_ENVELOPE + 1];
  for (int i = 0; i < 16; i++) {
    size_t n = _link.receive(item, sizeof(item));
    if (!n) break;
    handleInbound(item, n);
  }

  if (_live) {
    flushGap();
    pump(PUMP_BUDGET);
    sendOtaStatuses();

    unsigned long now = millis();
    if (now - _last_ping_ms > PING_INTERVAL_MS) {
      _last_ping_ms = now;
      uint8_t env[5] = { WS_T_PING };
      ws_put_u32(env + 1, ++_ping_nonce);
      sendEnvelope(env, sizeof(env));
    }
    if (now - _last_rx_ms > IDLE_TIMEOUT_MS) {
      WSI_LOG("server silent for %lus, reconnecting", (now - _last_rx_ms) / 1000);
      _last_rx_ms = now;
      _link.requestReconnect();
    }
  }

  if (_server_inflight && millis() - _inflight_since > INFLIGHT_TIMEOUT_MS) {
    _server_inflight = false;   // a command that produced no terminal reply
  }

  _ota.loop();
}

void WebSocketInterface::handleInbound(const uint8_t* item, size_t len) {
  switch (item[0]) {
    case LINK_EV_CONNECTED:
      _gen = len > 1 ? item[1] : 0;
      _link_up = true;
      setLive(false);
      _last_rx_ms = millis();
      sendHello();
      break;
    case LINK_EV_DISCONNECTED:
      _link_up = false;
      setLive(false);
      _server_inflight = false;
      _cmd_count = 0;
      break;
    case LINK_EV_ENVELOPE:
      if (len > 1) handleEnvelope(item + 1, len - 1);
      break;
  }
}

void WebSocketInterface::handleEnvelope(const uint8_t* env, size_t len) {
  _last_rx_ms = millis();
  WsGuard::heardServer();
  uint8_t type = env[0];
  const uint8_t* b = env + 1;
  int blen = (int)len - 1;

  switch (type) {
    case WS_T_WELCOME: {
      if (blen < 13) break;
      uint32_t boot = ws_get_u32(b + 1);
      uint32_t acked = ws_get_u32(b + 5);
      uint32_t server_time = ws_get_u32(b + 9);
      if (boot == _boot_id) _ring.ackUpTo(acked);
      else acked = 0;
      _send_cursor = acked + 1 > _ring.oldestSeq() ? acked + 1 : _ring.oldestSeq();
      setLive(true);
      _replay_from = _ring.oldestSeq();
      _replay_to = _ring.nextSeq();
      _last_ping_ms = millis();
      WSI_LOG("WELCOME acked %u, replaying %u", (unsigned)acked, (unsigned)(_ring.nextSeq() - _send_cursor));
      if (_on_time && server_time) _on_time(server_time);
      _ota.onWelcome();
      break;
    }
    case WS_T_ACK:
      if (blen >= 4) _ring.ackUpTo(ws_get_u32(b));
      break;
    case WS_T_CMD:
      if (blen < 1 || blen > MAX_FRAME_SIZE) break;
      if (_cmd_count >= CMD_FIFO) { WSI_LOG("command FIFO full, dropping 0x%02x", b[0]); break; }
      {
        CmdSlot& c = _cmds[(_cmd_head + _cmd_count) % CMD_FIFO];
        c.len = (uint16_t)blen;
        memcpy(c.data, b, blen);
        _cmd_count++;
      }
      break;
    case WS_T_PING: {
      if (blen < 4) break;
      uint8_t pong[5] = { WS_T_PONG };
      memcpy(pong + 1, b, 4);
      sendEnvelope(pong, sizeof(pong));
      break;
    }
    case WS_T_PONG:
      break;
    case WS_T_OTA_OFFER: {
      WsOtaOffer o = {};
      int p = 0, n;
      if ((n = ws_get_str(b + p, blen - p, o.version, sizeof(o.version))) < 0) break;
      p += n;
      if (blen - p < 4 + 32 + 64) break;
      o.size = ws_get_u32(b + p); p += 4;
      memcpy(o.sha256, b + p, 32); p += 32;
      memcpy(o.signature, b + p, 64); p += 64;
      if ((n = ws_get_str(b + p, blen - p, o.url, sizeof(o.url))) < 0) break;
      _ota.start(o);
      break;
    }
    default:
      WSI_LOG("ignoring envelope type 0x%02x", type);
      break;
  }
}

void WebSocketInterface::sendHello() {
  uint8_t env[WS_MAX_ENVELOPE];
  int p = 0;
  env[p++] = WS_T_HELLO;
  env[p++] = WS_PROTOCOL_VERSION;
  ws_put_u32(env + p, WS_CAP_PUSH_MESSAGES | WS_CAP_OTA); p += 4;
  ws_put_u32(env + p, _boot_id); p += 4;
  ws_put_u32(env + p, _ring.oldestSeq()); p += 4;
  ws_put_u32(env + p, _ring.nextSeq()); p += 4;
  p += ws_put_str(env + p, WS_FW_VERSION);
  p += ws_put_str(env + p, WS_BOARD);
  memcpy(env + p, _pubkey, 32); p += 32;
  env[p++] = _ota.helloResult();
  env[p++] = WsGuard::resetReason();   // optional trailing byte; older servers ignore it
  sendEnvelope(env, p);
  WSI_LOG("HELLO sent (holding %u..%u, last reset %u)", (unsigned)_ring.oldestSeq(), (unsigned)(_ring.nextSeq() - 1), (unsigned)WsGuard::resetReason());
}

bool WebSocketInterface::sendEnvelope(const uint8_t* env, size_t len) {
  if (!_link_up) return false;
  return _link.send(_gen, env, len);
}

void WebSocketInterface::flushGap() {
  if (!_gap_count) return;
  uint8_t env[9] = { WS_T_GAP };
  ws_put_u32(env + 1, _gap_first);
  ws_put_u32(env + 5, _gap_count);
  if (sendEnvelope(env, sizeof(env))) {
    WSI_LOG("reported GAP of %u from seq %u", (unsigned)_gap_count, (unsigned)_gap_first);
    _gap_count = 0;
  }
}

void WebSocketInterface::pump(int budget) {
  uint8_t env[5 + MAX_FRAME_SIZE];
  while (_live && budget-- > 0 && _send_cursor < _ring.nextSeq()) {
    const uint8_t* frame;
    size_t len;
    if (!_ring.get(_send_cursor, &frame, &len)) { _send_cursor = _ring.oldestSeq(); continue; }
    env[0] = WS_T_PUSH;
    ws_put_u32(env + 1, _send_cursor);
    memcpy(env + 5, frame, len);
    if (!sendEnvelope(env, 5 + len)) break;   // outbound full: retry next loop
    _send_cursor++;
  }
}

// Called right before a guard restart; nothing may be pushed afterwards.
void WebSocketInterface::saveRing() {
  if (_ring.count() == 0) return;
  SPIFFS.remove(RING_FILE);
  size_t total = SPIFFS.totalBytes(), used = SPIFFS.usedBytes();
  size_t room = total > used + RING_FILE_MARGIN ? total - used - RING_FILE_MARGIN : 0;
  unsigned long start = millis();
  bool ok = false;
  File f = SPIFFS.open(RING_FILE, "w");
  if (f) {
    WsRingSession session;
    session.bootId = _boot_id;
    session.gapFirst = _gap_first;
    session.gapCount = _gap_count;
    FileSink sink(f);
    ok = WsRingStore::save(_ring, session, room, sink) && sink.flush();
    f.close();
  }
  if (!ok) SPIFFS.remove(RING_FILE);
  WSI_LOG("%s %u waiting frames before restart (%lu ms)", ok ? "saved" : "COULD NOT SAVE", (unsigned)_ring.count(), millis() - start);
}

// Resumes the saved session, if there is one. The file is deleted either way:
// it must never be used twice (see WsRingStore.h).
bool WebSocketInterface::restoreRing() {
  if (!SPIFFS.exists(RING_FILE)) return false;
  // If the last run crashed, reading this file may be why: never try it twice.
  uint8_t why = WsGuard::resetReason();
  if (why == WS_RESET_PANIC || why == WS_RESET_INT_WDT || why == WS_RESET_TASK_WDT || why == WS_RESET_OTHER_WDT) {
    SPIFFS.remove(RING_FILE);
    WSI_LOG("last run crashed, discarding the saved frames");
    return false;
  }
  WsRingSession session;
  bool ok = false;
  File f = SPIFFS.open(RING_FILE, "r");
  if (f) {
    FileSource source(f);
    ok = WsRingStore::load(_ring, &session, source);
    f.close();
  }
  if ((!SPIFFS.remove(RING_FILE) || SPIFFS.exists(RING_FILE)) && ok) {
    WSI_LOG("could not delete the saved frames, not using them");
    _ring.reset(1);
    ok = false;
  }
  if (!ok) { WSI_LOG("saved frames unusable, starting fresh"); return false; }
  _boot_id = session.bootId;
  _gap_first = session.gapFirst;
  _gap_count = session.gapCount;
  _send_cursor = _ring.oldestSeq();
  WSI_LOG("restored %u waiting frames from before the restart", (unsigned)_ring.count());
  return true;
}

void WebSocketInterface::sendOtaStatuses() {
  WsOtaStatus s;
  while (_ota.pollStatus(&s)) {
    uint8_t env[3 + 1 + sizeof(s.detail)];
    int p = 0;
    env[p++] = WS_T_OTA_STATUS;
    env[p++] = s.state;
    env[p++] = s.progress;
    p += ws_put_str(env + p, s.detail);
    sendEnvelope(env, p);
  }
}

// --- display ---

static uint32_t uptimeSecs() { return (uint32_t)(esp_timer_get_time() / 1000000LL); }

void WebSocketInterface::setLive(bool live) {
  if (live == _live) return;
  _live = live;
  _live_changed = uptimeSecs();
  if (live) _ever_live = true;
}

void WebSocketInterface::getStatus(WsStatus* s) const {
  s->setupIssue = _setup_issue;
  s->resetReason = WsGuard::resetReason();
  s->uptimeSecs = uptimeSecs();
  if (!_ready) return;

  s->wifiUp = WiFi.status() == WL_CONNECTED;
  s->live = _live;
  s->everLive = _ever_live;
  s->otaBusy = _ota.busy();
  s->stateSecs = s->uptimeSecs - _live_changed;
  s->waiting = _ring.count();
  s->lost = WsGuard::lostBefore() + _overflowed;

  uint32_t total = _replay_to - _replay_from;
  uint32_t oldest = _ring.oldestSeq();
  if (_live && total >= REPLAY_SHOW_MIN && oldest < _replay_to) {
    s->replaying = true;
    s->replayPct = (uint8_t)((uint64_t)(oldest - _replay_from) * 100 / total);
  }

  if (!_live) {
    uint32_t ms = WsGuard::msUntilRestart(s->wifiUp, s->otaBusy);
    uint32_t rollback = _ota.msUntilRollback();   // also ends in a restart
    if (rollback < ms) ms = rollback;
    if (ms != UINT32_MAX) s->restartInSecs = ms / 1000;
  }
}
