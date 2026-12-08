#include <gtest/gtest.h>
#include "helpers/ws/WsPushRing.h"
#include "helpers/ws/WsProtocol.h"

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
