#include <gtest/gtest.h>
#include "helpers/ws/WsPushRing.h"
#include "helpers/ws/WsProtocol.h"
#include "helpers/ws/WsHealth.h"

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
