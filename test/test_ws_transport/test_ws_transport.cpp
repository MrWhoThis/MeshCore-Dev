#include <gtest/gtest.h>
#include "helpers/ws/WsPushRing.h"
#include "helpers/ws/WsProtocol.h"
#include "helpers/ws/WsHealth.h"
#include "helpers/ws/WsStatus.h"
#include <string>

// --- WsPushRing: the replay buffer behind ack/replay/GAP ---

static uint8_t frameOf(uint8_t tag, uint8_t out[4]) {
  out[0] = 0x88; out[1] = tag; out[2] = 0; out[3] = 0;
  return 4;
}

TEST(WsPushRing, AssignsContiguousSeqStartingAtOne) {
  WsPushRing r;
  ASSERT_TRUE(r.begin(8));
  uint8_t f[4];
  EXPECT_EQ(r.push(f, frameOf(1, f), nullptr), 1u);
  EXPECT_EQ(r.push(f, frameOf(2, f), nullptr), 2u);
  EXPECT_EQ(r.oldestSeq(), 1u);
  EXPECT_EQ(r.nextSeq(), 3u);
  EXPECT_EQ(r.count(), 2u);
}

TEST(WsPushRing, GetReturnsTheStoredFrame) {
  WsPushRing r;
  r.begin(4);
  uint8_t f[4];
  r.push(f, frameOf(7, f), nullptr);
  const uint8_t* got; size_t len;
  ASSERT_TRUE(r.get(1, &got, &len));
  EXPECT_EQ(len, 4u);
  EXPECT_EQ(got[1], 7);
  EXPECT_FALSE(r.get(2, &got, &len));
  EXPECT_FALSE(r.get(0, &got, &len));
}

TEST(WsPushRing, AckFreesUpToAndIncludingSeq) {
  WsPushRing r;
  r.begin(8);
  uint8_t f[4];
  for (int i = 0; i < 5; i++) r.push(f, frameOf(i, f), nullptr);
  r.ackUpTo(3);
  EXPECT_EQ(r.oldestSeq(), 4u);
  EXPECT_EQ(r.count(), 2u);
  r.ackUpTo(2);                 // stale ack is a no-op
  EXPECT_EQ(r.oldestSeq(), 4u);
  r.ackUpTo(100);               // ack beyond what we hold clamps
  EXPECT_EQ(r.count(), 0u);
  EXPECT_EQ(r.oldestSeq(), 6u);
}

TEST(WsPushRing, OverflowDropsOldestAndReportsIt) {
  WsPushRing r;
  r.begin(3);
  uint8_t f[4];
  uint32_t dropped = 99;
  for (int i = 1; i <= 3; i++) { r.push(f, frameOf(i, f), &dropped); EXPECT_EQ(dropped, 0u); }
  r.push(f, frameOf(4, f), &dropped);
  EXPECT_EQ(dropped, 1u);
  r.push(f, frameOf(5, f), &dropped);
  EXPECT_EQ(dropped, 2u);
  EXPECT_EQ(r.oldestSeq(), 3u);
  const uint8_t* got; size_t len;
  ASSERT_TRUE(r.get(5, &got, &len));
  EXPECT_EQ(got[1], 5);         // slot reuse doesn't corrupt newer entries
  ASSERT_TRUE(r.get(3, &got, &len));
  EXPECT_EQ(got[1], 3);
}

TEST(WsPushRing, TruncatesOversizedFrames) {
  WsPushRing r;
  r.begin(2);
  uint8_t big[MAX_FRAME_SIZE + 20] = {0x88};
  r.push(big, sizeof(big), nullptr);
  const uint8_t* got; size_t len;
  ASSERT_TRUE(r.get(1, &got, &len));
  EXPECT_EQ(len, (size_t)MAX_FRAME_SIZE);
}

// --- WsProtocol helpers: byte layout must match proxy/ws-envelope.js ---

TEST(WsProtocol, U32IsLittleEndian) {
  uint8_t b[4];
  ws_put_u32(b, 0xdeadbeef);
  EXPECT_EQ(b[0], 0xef); EXPECT_EQ(b[1], 0xbe); EXPECT_EQ(b[2], 0xad); EXPECT_EQ(b[3], 0xde);
  EXPECT_EQ(ws_get_u32(b), 0xdeadbeefu);
}

TEST(WsProtocol, StringsAreLengthPrefixed) {
  uint8_t b[16];
  EXPECT_EQ(ws_put_str(b, "v4"), 3);
  EXPECT_EQ(b[0], 2); EXPECT_EQ(b[1], 'v'); EXPECT_EQ(b[2], '4');
  char out[8];
  EXPECT_EQ(ws_get_str(b, 3, out, sizeof(out)), 3);
  EXPECT_STREQ(out, "v4");
  EXPECT_EQ(ws_get_str(b, 2, out, sizeof(out)), -1);   // truncated input
  char tiny[2];
  EXPECT_EQ(ws_get_str(b, 3, tiny, sizeof(tiny)), 3);  // consumes all, truncates output
  EXPECT_STREQ(tiny, "v");
}

TEST(WsProtocol, PushEnvelopeMatchesServerLayout) {
  // proxy/ws-envelope.js encodePush(0x01020304, [0x88, 0xaa]) =
  //   03 04 03 02 01 88 aa
  uint8_t env[7];
  env[0] = WS_T_PUSH;
  ws_put_u32(env + 1, 0x01020304);
  env[5] = 0x88; env[6] = 0xaa;
  const uint8_t expected[] = { 0x03, 0x04, 0x03, 0x02, 0x01, 0x88, 0xaa };
  EXPECT_EQ(memcmp(env, expected, sizeof(env)), 0);
}

TEST(WsProtocol, TypeAndCapConstantsMatchServer) {
  EXPECT_EQ(WS_T_HELLO, 0x01);  EXPECT_EQ(WS_T_WELCOME, 0x02); EXPECT_EQ(WS_T_PUSH, 0x03);
  EXPECT_EQ(WS_T_CMD, 0x04);    EXPECT_EQ(WS_T_RESP, 0x05);    EXPECT_EQ(WS_T_ACK, 0x06);
  EXPECT_EQ(WS_T_GAP, 0x07);    EXPECT_EQ(WS_T_PING, 0x08);    EXPECT_EQ(WS_T_PONG, 0x09);
  EXPECT_EQ(WS_T_OTA_OFFER, 0x0A); EXPECT_EQ(WS_T_OTA_STATUS, 0x0B);
  EXPECT_EQ(WS_CAP_PUSH_MESSAGES, 1u); EXPECT_EQ(WS_CAP_OTA, 2u);
  EXPECT_EQ(WS_OTA_CONFIRMED, 6); EXPECT_EQ(WS_OTA_ROLLED_BACK, 7);
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}

// --- WsHealth: when the guard kicks WiFi or restarts the radio ---

static const uint32_t MIN = 60UL * 1000UL;
static const WsHealthConfig kCfg = { 2 * MIN, 10 * MIN, 30 * MIN, 2 * MIN };

// Everything healthy as of `now`, with WiFi as given.
static WsHealthInputs fresh(uint32_t now, bool wifi = true) {
  WsHealthInputs in;
  in.wifiUp = wifi; in.otaBusy = false;
  in.serverHeardMs = now; in.loopBeatMs = now; in.linkBeatMs = now;
  return in;
}

TEST(WsHealth, HealthyLinkDoesNothing) {
  WsHealth h(kCfg);
  h.begin(0);
  for (uint32_t t = 0; t < 120 * MIN; t += 1000) EXPECT_EQ(h.check(t, fresh(t)), WS_HEALTH_OK);
}

TEST(WsHealth, KicksWifiEveryKickIntervalThenRestarts) {
  WsHealth h(kCfg);
  h.begin(0);
  int kicks = 0;
  uint32_t t = 0;
  WsHealthAction a = WS_HEALTH_OK;
  for (; t <= 11 * MIN; t += 1000) {
    WsHealthInputs in = fresh(t, false);   // tasks alive, server "heard" (isolate the WiFi rule)
    a = h.check(t, in);
    if (a == WS_HEALTH_KICK_WIFI) kicks++;
    if (a == WS_HEALTH_REBOOT) break;
  }
  EXPECT_EQ(a, WS_HEALTH_REBOOT);
  EXPECT_EQ(h.rebootReason(), WS_RESET_GUARD_NO_WIFI);
  EXPECT_EQ(t, 10 * MIN);
  EXPECT_EQ(kicks, 4);   // at 2, 4, 6 and 8 minutes
}

TEST(WsHealth, WifiComingBackResetsTheClock) {
  WsHealth h(kCfg);
  h.begin(0);
  EXPECT_EQ(h.check(9 * MIN, fresh(9 * MIN, false)), WS_HEALTH_KICK_WIFI);
  EXPECT_EQ(h.check(9 * MIN + 1000, fresh(9 * MIN + 1000, true)), WS_HEALTH_OK);
  // down again: a fresh 2 min before the next kick, 10 min before a restart
  EXPECT_EQ(h.check(10 * MIN, fresh(10 * MIN, false)), WS_HEALTH_OK);
  EXPECT_EQ(h.check(11 * MIN + 1000, fresh(11 * MIN + 1000, false)), WS_HEALTH_KICK_WIFI);
  EXPECT_EQ(h.check(19 * MIN, fresh(19 * MIN, false)), WS_HEALTH_KICK_WIFI);
  EXPECT_EQ(h.check(19 * MIN + 1001, fresh(19 * MIN + 1001, false)), WS_HEALTH_REBOOT);
}

TEST(WsHealth, ServerSilentRestartsAfterLimit) {
  WsHealth h(kCfg);
  h.begin(0);
  WsHealthInputs in = fresh(30 * MIN - 1);
  in.serverHeardMs = 0;
  EXPECT_EQ(h.check(30 * MIN - 1, in), WS_HEALTH_OK);
  in = fresh(30 * MIN);
  in.serverHeardMs = 0;
  EXPECT_EQ(h.check(30 * MIN, in), WS_HEALTH_REBOOT);
  EXPECT_EQ(h.rebootReason(), WS_RESET_GUARD_NO_SERVER);
}

TEST(WsHealth, ServerRuleCanBeTurnedOff) {
  WsHealthConfig cfg = kCfg;
  cfg.serverRebootMs = 0;
  WsHealth h(cfg);
  h.begin(0);
  WsHealthInputs in = fresh(500 * MIN);
  in.serverHeardMs = 0;
  EXPECT_EQ(h.check(500 * MIN, in), WS_HEALTH_OK);
}

TEST(WsHealth, StalledTasksRestart) {
  WsHealth h(kCfg);
  h.begin(0);
  WsHealthInputs in = fresh(5 * MIN);
  in.loopBeatMs = 3 * MIN;
  EXPECT_EQ(h.check(5 * MIN, in), WS_HEALTH_REBOOT);
  EXPECT_EQ(h.rebootReason(), WS_RESET_GUARD_LOOP_STALL);

  in = fresh(5 * MIN);
  in.linkBeatMs = 3 * MIN - 1;
  EXPECT_EQ(h.check(5 * MIN, in), WS_HEALTH_REBOOT);
  EXPECT_EQ(h.rebootReason(), WS_RESET_GUARD_LINK_STALL);
}

TEST(WsHealth, OtaDownloadHoldsOffLinkRestartsButNotStalls) {
  WsHealth h(kCfg);
  h.begin(0);
  WsHealthInputs in = fresh(40 * MIN, false);
  in.otaBusy = true;
  in.serverHeardMs = 0;
  EXPECT_EQ(h.check(40 * MIN, in), WS_HEALTH_OK);
  in.loopBeatMs = 0;
  EXPECT_EQ(h.check(40 * MIN, in), WS_HEALTH_REBOOT);
  EXPECT_EQ(h.rebootReason(), WS_RESET_GUARD_LOOP_STALL);
}

TEST(WsHealth, SurvivesMillisWraparound) {
  WsHealth h(kCfg);
  uint32_t start = 0xFFFFFFFFu - 30 * 1000;   // 30 s before millis() wraps
  h.begin(start);
  uint32_t t = start;
  for (int i = 0; i < 60; i++, t += 1000) EXPECT_EQ(h.check(t, fresh(t)), WS_HEALTH_OK);
  EXPECT_EQ(h.check(start + 2 * MIN, fresh(start + 2 * MIN, false)), WS_HEALTH_OK);   // was up a moment ago
  EXPECT_EQ(h.check(start + 4 * MIN + 1000, fresh(start + 4 * MIN + 1000, false)), WS_HEALTH_KICK_WIFI);
}

TEST(WsHealth, CountdownPicksTheSoonerRestart) {
  WsHealthInputs in = fresh(0);
  EXPECT_EQ(WsHealth::msUntilRestart(kCfg, 12 * MIN, in, 12 * MIN), 18 * MIN);   // only the server is silent
  in.wifiUp = false;
  EXPECT_EQ(WsHealth::msUntilRestart(kCfg, 6 * MIN, in, 0), 4 * MIN);            // WiFi limit comes first
  EXPECT_EQ(WsHealth::msUntilRestart(kCfg, 29 * MIN, in, 28 * MIN), 1 * MIN);    // server limit comes first
  EXPECT_EQ(WsHealth::msUntilRestart(kCfg, 40 * MIN, in, 0), 0u);
  EXPECT_EQ(WsHealth::msUntilRestart(kCfg, 0u - 5, fresh(0), 0), 30 * MIN);      // stamped just after now
  in.otaBusy = true;
  EXPECT_EQ(WsHealth::msUntilRestart(kCfg, 40 * MIN, in, 0), UINT32_MAX);
  WsHealthConfig never = kCfg;
  never.serverRebootMs = 0;
  EXPECT_EQ(WsHealth::msUntilRestart(never, 40 * MIN, fresh(0), 0), UINT32_MAX);
}

// The countdown on the display must reach zero exactly when check() restarts.
TEST(WsHealth, CountdownAgreesWithTheRestart) {
  for (bool wifi : {false, true}) {
    WsHealth h(kCfg);
    h.begin(0);
    WsHealthInputs in = fresh(0, wifi);
    bool restarted = false;
    for (uint32_t t = 0; t <= 31 * MIN && !restarted; t += 1000) {
      in.loopBeatMs = in.linkBeatMs = t;
      restarted = h.check(t, in) == WS_HEALTH_REBOOT;
      EXPECT_EQ(WsHealth::msUntilRestart(kCfg, t, in, wifi ? t : 0) == 0, restarted) << t;
    }
    EXPECT_TRUE(restarted);
  }
}

// --- WsStatus: what the display says ---

static WsStatus working() {
  WsStatus s;
  s.wifiUp = s.live = s.everLive = true;
  s.stateSecs = 4 * 3600 + 12 * 60;
  s.uptimeSecs = 3 * 86400 + 4 * 3600;
  s.resetReason = WS_RESET_POWER_ON;
  s.heardAny = s.rateKnown = true;
  s.heardPerHour = 48;
  s.heardAgoSecs = 12;
  return s;
}

static std::string row(const WsStatusView& v, int i) { return std::string(v.left[i]) + "|" + v.right[i]; }

static void expectFits(const WsStatusView& v) {
  EXPECT_LE(12 * strlen(v.big) + 6 * strlen(v.time), 128u) << v.big << " " << v.time;
  for (int i = 0; i < WS_STATUS_ROWS; i++) {
    size_t l = strlen(v.left[i]), r = strlen(v.right[i]);
    EXPECT_LE(l + r + (r ? 1 : 0), (size_t)WS_STATUS_COLS) << row(v, i);
  }
}

TEST(WsStatus, Live) {
  WsStatusView v;
  wsStatusView(working(), &v);
  EXPECT_STREQ(v.big, "LIVE");
  EXPECT_STREQ(v.time, "4h12m");
  EXPECT_EQ(row(v, 0), "Waiting 0|Lost 0");
  EXPECT_EQ(row(v, 1), "Heard 48/h|12s ago");
  EXPECT_EQ(row(v, 2), "Up 3d04h|Rst power");
}

TEST(WsStatus, SaysWhichPartIsDown) {
  WsStatus s = working();
  s.live = false;
  s.stateSecs = 12 * 60;
  s.waiting = 312;
  s.restartInSecs = 18 * 60;
  WsStatusView v;
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "NO PROXY");
  EXPECT_EQ(row(v, 0), "Waiting 312|Lost 0");
  EXPECT_EQ(row(v, 2), "Restarts in 18m|");
  s.wifiUp = false;
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "NO WIFI");
  s.otaBusy = true;
  wsStatusView(s, &v);
  EXPECT_EQ(row(v, 2), "Updating, keep power|");
}

TEST(WsStatus, BootIsNotAFaultAtFirst) {
  WsStatus s;
  s.stateSecs = 5;
  WsStatusView v;
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "STARTING");
  EXPECT_EQ(row(v, 1), "Heard nothing yet|");
  s.stateSecs = 30;
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "NO WIFI");
  s.stateSecs = 5;
  s.everLive = true;   // a drop later on is a fault straight away
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "NO WIFI");
}

TEST(WsStatus, Replay) {
  WsStatus s = working();
  s.replaying = true;
  s.replayPct = 74;
  WsStatusView v;
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "REPLAY 74%");
  EXPECT_STREQ(v.time, "");
  s.replayPct = 100;
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "REPLAY 99%");
}

TEST(WsStatus, SetupSaysWhatToType) {
  WsStatus s;
  WsStatusView v;
  s.setupIssue = WS_SETUP_NO_TOKEN;
  wsStatusView(s, &v);
  EXPECT_STREQ(v.big, "SETUP");
  EXPECT_STREQ(v.left[0], "Proxy token not set");
  EXPECT_STREQ(v.left[2], "set ws.token <token>");
  for (int i = WS_SETUP_WIFI_OFF; i <= WS_SETUP_NO_TASK; i++) {
    s.setupIssue = (WsSetupIssue)i;
    wsStatusView(s, &v);
    EXPECT_STRNE(v.left[0], "");
    expectFits(v);
  }
}

TEST(WsStatus, EveryLineFitsTheDisplay) {
  const uint32_t durations[] = { 0, 59, 60, 3599, 3600, 35999, 36000, 86399, 86400, 863999, 864000, 0xFFFFFFFEu };
  const uint32_t counts[] = { 0, 999, 1000, 8000, 999001, 0xFFFFFFFFu };
  char buf[16];
  for (uint32_t d : durations) { wsFormatDuration(buf, sizeof(buf), d); EXPECT_LE(strlen(buf), 5u) << buf; }
  for (uint32_t c : counts) { wsFormatCount(buf, sizeof(buf), c); EXPECT_LE(strlen(buf), 4u) << buf; }
  for (int r = 0; r < 256; r++) EXPECT_LE(strlen(wsResetReasonShort(r)), 8u);
  for (uint32_t d : durations) for (uint32_t c : counts) for (int mode = 0; mode < 16; mode++) {
    WsStatus s = working();
    s.live = mode & 1; s.wifiUp = mode & 2; s.replaying = mode & 4; s.rateKnown = mode & 8;
    s.stateSecs = s.uptimeSecs = s.heardAgoSecs = s.restartInSecs = d;
    s.lost = s.heardPerHour = c;
    s.waiting = c < 99000 ? c : 99000;   // the ring holds 8000; 99000 would not fit in PSRAM
    s.resetReason = WS_RESET_SOFTWARE;
    WsStatusView v;
    wsStatusView(s, &v);
    expectFits(v);
  }
}

TEST(WsStatus, CountsRoundUp) {
  char buf[8];
  wsFormatCount(buf, sizeof(buf), 1001);
  EXPECT_STREQ(buf, "2k");   // never understate a loss
  wsFormatCount(buf, sizeof(buf), 8000);
  EXPECT_STREQ(buf, "8k");
}

TEST(WsRateMeter, SteadyTrafficGivesTheHourlyRate) {
  WsRateMeter m;
  uint32_t total = 0;
  for (uint32_t t = 100; t < 100 + 3 * 3600; t++) {
    if ((t - 100) % 60 == 30) total++;   // one a minute
    m.update(total, t);
    EXPECT_EQ(m.known(), t - 100 >= 600);
    if (m.known()) { EXPECT_GE(m.perHour(), 54u) << t; EXPECT_LE(m.perHour(), 66u) << t; }
  }
}

TEST(WsRateMeter, ForgetsOldTrafficAndSurvivesAReset) {
  WsRateMeter m;
  m.update(0, 0);
  EXPECT_FALSE(m.heardAny());
  m.update(50, 10);
  EXPECT_TRUE(m.heardAny());
  m.update(50, 1000);
  EXPECT_EQ(m.heardAgoSecs(), 990u);
  EXPECT_GT(m.perHour(), 0u);
  m.update(50, 10 + 3700);
  EXPECT_EQ(m.perHour(), 0u);
  m.update(3, 4000);            // counters were reset, then three packets
  EXPECT_EQ(m.heardAgoSecs(), 0u);
  EXPECT_EQ(m.perHour(), 3u * 3600 / (3000 + 400));
  m.update(3, 4000 + 50000);    // long gap between updates
  EXPECT_EQ(m.perHour(), 0u);
}
