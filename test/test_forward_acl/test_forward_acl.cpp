#include <gtest/gtest.h>
#include <string.h>
#include <string>
#include <vector>
#include "../../examples/simple_repeater/ForwardACL.h"

using namespace mesh;

// captured packet: flood TXT_MSG, 6 hops of 1-byte hashes (c8 bc d3 0d 12 ab), dest 7d, src 08
static const char* CAPTURED =
  "0906c8bcd30d12ab7d080b4ae3da7891cbe28d5b67e2e746eeea42bb47e3d02e5a529918ca3e01e702890bd5";

static Packet fromHex(const char* hex) {
  uint8_t raw[256];
  size_t n = strlen(hex) / 2;
  for (size_t i = 0; i < n; i++) {
    unsigned int b;
    sscanf(&hex[i * 2], "%2x", &b);
    raw[i] = (uint8_t)b;
  }
  Packet p;
  EXPECT_TRUE(p.readFrom(raw, (uint8_t)n));
  return p;
}

static AclEntry rule(const char* hop, const char* src, const char* dst) {
  AclEntry e;
  EXPECT_TRUE(ForwardACL::parseEntry(hop, src, dst, e)) << hop << " " << src << " " << dst;
  return e;
}

static bool blockedBy(const char* hop, const char* src, const char* dst, const Packet& p) {
  ForwardACL acl;
  std::string cmd = std::string(" add ") + hop + " " + src + " " + dst;
  char reply[160];
  EXPECT_TRUE(acl.handleCommand(cmd.c_str(), reply)) << reply;
  acl.setEnabled(true);
  return acl.shouldBlock(&p);
}

TEST(ForwardACL, CapturedPacketDecodes) {
  Packet p = fromHex(CAPTURED);
  EXPECT_EQ(p.getRouteType(), ROUTE_TYPE_FLOOD);
  EXPECT_EQ(p.getPayloadType(), PAYLOAD_TYPE_TXT_MSG);
  EXPECT_EQ(p.getPathHashCount(), 6);
  EXPECT_EQ(p.getPathHashSize(), 1);
  EXPECT_EQ(p.path[0], 0xc8);
  EXPECT_EQ(p.payload[0], 0x7d);
  EXPECT_EQ(p.payload[1], 0x08);
}

TEST(ForwardACL, CapturedPacketBlocked) {
  Packet p = fromHex(CAPTURED);
  EXPECT_TRUE(blockedBy("c8", "08", "7d", p));
  EXPECT_TRUE(blockedBy("C8", "*", "*", p));
  EXPECT_TRUE(blockedBy("*", "08", "*", p));
  EXPECT_TRUE(blockedBy("c8f2", "08", "7d", p));   // 2-byte rule vs 1-byte path: first byte only
}

TEST(ForwardACL, CapturedPacketNotBlocked) {
  Packet p = fromHex(CAPTURED);
  EXPECT_FALSE(blockedBy("bc", "08", "7d", p));    // bc is the 2nd hop, not the first
  EXPECT_FALSE(blockedBy("c8", "09", "*", p));
}

TEST(ForwardACL, DisabledAllowsEverything) {
  Packet p = fromHex(CAPTURED);
  ForwardACL acl;
  char reply[160];
  acl.handleCommand("add c8 08 7d", reply);
  EXPECT_FALSE(acl.shouldBlock(&p));
  acl.handleCommand("on", reply);
  EXPECT_TRUE(acl.shouldBlock(&p));
  acl.handleCommand("off", reply);
  EXPECT_FALSE(acl.shouldBlock(&p));
  EXPECT_EQ(acl.getCount(), 1);   // entries kept when off
}

TEST(ForwardACL, DirectPacketIgnoresHopRules) {
  Packet p = fromHex(CAPTURED);
  p.header = (p.header & ~PH_ROUTE_MASK) | ROUTE_TYPE_DIRECT;
  EXPECT_FALSE(blockedBy("c8", "08", "7d", p));
  EXPECT_TRUE(blockedBy("*", "08", "7d", p));

  p.header = (p.header & ~PH_ROUTE_MASK) | ROUTE_TYPE_TRANSPORT_DIRECT;
  EXPECT_FALSE(blockedBy("c8", "08", "7d", p));
  EXPECT_TRUE(blockedBy("*", "08", "7d", p));
}

TEST(ForwardACL, TransportFloodUsesPathAccessors) {
  // same packet as TRANSPORT_FLOOD: 4 transport-code bytes precede the path length on the wire
  std::string hex = std::string("08") + "11223344" + (CAPTURED + 2);
  Packet p = fromHex(hex.c_str());
  ASSERT_EQ(p.getRouteType(), ROUTE_TYPE_TRANSPORT_FLOOD);
  EXPECT_EQ(p.path[0], 0xc8);
  EXPECT_TRUE(blockedBy("c8", "08", "7d", p));
  EXPECT_FALSE(blockedBy("11", "08", "7d", p));
}

TEST(ForwardACL, TwoByteHashFlood) {
  Packet p = fromHex(CAPTURED);
  // re-encode path as 2 hops of 2-byte hashes: c8f2, bcd3
  p.setPathHashSizeAndCount(2, 2);
  p.path[0] = 0xc8; p.path[1] = 0xf2; p.path[2] = 0xbc; p.path[3] = 0xd3;
  EXPECT_TRUE(blockedBy("c8", "08", "7d", p));     // 1-byte rule prefix-matches
  EXPECT_TRUE(blockedBy("c8f2", "08", "7d", p));   // exact
  EXPECT_FALSE(blockedBy("c8f3", "08", "7d", p));
  EXPECT_FALSE(blockedBy("bcd3", "08", "7d", p));
}

TEST(ForwardACL, ZeroHopFlood) {
  Packet p = fromHex(CAPTURED);
  p.setPathHashSizeAndCount(1, 0);
  EXPECT_FALSE(blockedBy("c8", "08", "7d", p));
  EXPECT_TRUE(blockedBy("*", "08", "7d", p));
}

TEST(ForwardACL, AdvertNeverBlocked) {
  Packet p = fromHex(CAPTURED);
  p.header = ROUTE_TYPE_FLOOD | (PAYLOAD_TYPE_ADVERT << PH_TYPE_SHIFT);
  EXPECT_FALSE(blockedBy("c8", "*", "*", p));
  EXPECT_FALSE(blockedBy("*", "08", "*", p));
  p.header = ROUTE_TYPE_FLOOD | (PAYLOAD_TYPE_GRP_TXT << PH_TYPE_SHIFT);
  EXPECT_FALSE(blockedBy("c8", "*", "*", p));
  p.header = ROUTE_TYPE_FLOOD | (PAYLOAD_TYPE_ACK << PH_TYPE_SHIFT);
  EXPECT_FALSE(blockedBy("c8", "*", "*", p));
}

TEST(ForwardACL, OtherCoveredTypesAndShortPayload) {
  Packet p = fromHex(CAPTURED);
  for (uint8_t t : { PAYLOAD_TYPE_REQ, PAYLOAD_TYPE_RESPONSE, PAYLOAD_TYPE_PATH }) {
    p.header = ROUTE_TYPE_FLOOD | (t << PH_TYPE_SHIFT);
    EXPECT_TRUE(blockedBy("c8", "08", "7d", p)) << (int)t;
  }
  p.payload_len = 1;
  EXPECT_FALSE(blockedBy("*", "*", "7d", p));
}

TEST(ForwardACL, HitCounters) {
  Packet p = fromHex(CAPTURED);
  ForwardACL acl;
  char reply[160];
  acl.handleCommand("add bc * *", reply);
  acl.handleCommand("add c8 * *", reply);
  acl.handleCommand("on", reply);
  EXPECT_TRUE(acl.shouldBlock(&p));
  EXPECT_TRUE(acl.shouldBlock(&p));
  EXPECT_EQ(acl.getHits(0), 0u);
  EXPECT_EQ(acl.getHits(1), 2u);
  acl.handleCommand("status", reply);
  EXPECT_STREQ(reply, "acl on, 2/32 entries, 2 hits");
  EXPECT_FALSE(acl.handleCommand("reset", reply));
  EXPECT_EQ(acl.getTotalHits(), 0u);
}

TEST(ForwardACL, CliErrors) {
  ForwardACL acl;
  char reply[160];
  EXPECT_FALSE(acl.handleCommand("add zz 08 7d", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add c 08 7d", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add c8f2a1b3 08 7d", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add 00f 08 7d", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add c8 008 7d", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add * * *", reply)); EXPECT_STREQ(reply, "ERR: all-wildcard rule");
  EXPECT_TRUE(acl.handleCommand("add C8 08 7D", reply)); EXPECT_STREQ(reply, "OK: 1");
  EXPECT_FALSE(acl.handleCommand("add c8 08 7d", reply)); EXPECT_STREQ(reply, "ERR: duplicate");
  EXPECT_FALSE(acl.handleCommand("del 2", reply)); EXPECT_STREQ(reply, "ERR: no such entry");
  EXPECT_FALSE(acl.handleCommand("del 0", reply)); EXPECT_STREQ(reply, "ERR: no such entry");
  EXPECT_FALSE(acl.handleCommand("del x", reply)); EXPECT_STREQ(reply, "ERR: no such entry");
  EXPECT_FALSE(acl.handleCommand("bogus", reply)); EXPECT_STREQ(reply, "ERR: unknown acl command");

  for (int i = 1; i < FWD_ACL_MAX_ENTRIES; i++) {
    char cmd[32];
    sprintf(cmd, "add * %02x *", i);
    EXPECT_TRUE(acl.handleCommand(cmd, reply)) << reply;
  }
  EXPECT_FALSE(acl.handleCommand("add * ff ff", reply)); EXPECT_STREQ(reply, "ERR: full");
}

TEST(ForwardACL, DelCompactsAndList) {
  ForwardACL acl;
  char reply[160];
  acl.handleCommand("add c8 08 7d", reply);
  acl.handleCommand("add c8f2 * 7d", reply);
  acl.handleCommand("add * 09 *", reply);
  acl.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:c8/08/7d h=0\n2:c8f2/*/7d h=0\n3:*/09/* h=0");
  EXPECT_TRUE(acl.handleCommand("del 2", reply));
  acl.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:c8/08/7d h=0\n2:*/09/* h=0");
  EXPECT_TRUE(acl.handleCommand("clear", reply));
  acl.handleCommand("list", reply);
  EXPECT_STREQ(reply, "(empty)");
}

TEST(ForwardACL, ListPaginationFitsReplyBuffer) {
  ForwardACL acl;
  char reply[200];
  for (int i = 0; i < FWD_ACL_MAX_ENTRIES; i++) {
    char cmd[32];
    // worst-case widths: 3-byte hops, alternating DM and group rules
    if (i & 1) sprintf(cmd, "add grp %02x%02x%02x %02x", i, i, i, i);
    else sprintf(cmd, "add %02x%02x%02x %02x %02x", i, i, i, i, i);
    EXPECT_TRUE(acl.handleCommand(cmd, reply)) << reply;
  }
  int pages = (FWD_ACL_MAX_ENTRIES + FWD_ACL_LIST_PAGE - 1) / FWD_ACL_LIST_PAGE;
  for (int pg = 1; pg <= pages; pg++) {
    char cmd[16];
    sprintf(cmd, "list %d", pg);
    acl.handleCommand(cmd, reply);
    // +3 for optional 'XX|' companion prefix, +9 per line for "h=0" growing to "h=4294967295"
    EXPECT_LT(strlen(reply) + 3 + 9 * FWD_ACL_LIST_PAGE, 160u) << reply;
  }
  acl.handleCommand("list 1", reply);
  char footer[24];
  sprintf(footer, "(page 1/%d)", pages);
  EXPECT_NE(strstr(reply, footer), nullptr) << reply;
  EXPECT_FALSE(acl.handleCommand("list 99", reply));
  EXPECT_STREQ(reply, "ERR: no such page");
}

TEST(ForwardACL, SerialiseRoundTrip) {
  ForwardACL acl;
  char reply[160];
  acl.handleCommand("add c8 08 7d", reply);
  acl.handleCommand("add c8f2 * 7d", reply);
  acl.handleCommand("on", reply);
  uint8_t buf[ForwardACL::MAX_SERIALISED_SIZE];
  size_t len = acl.serialise(buf, sizeof(buf));
  EXPECT_EQ(len, ForwardACL::HEADER_SIZE + 2 * ForwardACL::ENTRY_SIZE);

  ForwardACL b;
  EXPECT_TRUE(b.deserialise(buf, len));
  EXPECT_TRUE(b.isEnabled());
  b.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:c8/08/7d h=0\n2:c8f2/*/7d h=0");
}

TEST(ForwardACL, CorruptFileGivesEmptyDisabled) {
  ForwardACL acl;
  char reply[160];
  acl.handleCommand("add c8 08 7d", reply);
  acl.handleCommand("on", reply);
  uint8_t good[ForwardACL::MAX_SERIALISED_SIZE];
  size_t len = acl.serialise(good, sizeof(good));

  auto check_bad = [&](uint8_t* buf, size_t n) {
    ForwardACL b;
    b.setEnabled(true);
    EXPECT_FALSE(b.deserialise(buf, n));
    EXPECT_FALSE(b.isEnabled());
    EXPECT_EQ(b.getCount(), 0);
  };
  uint8_t buf[ForwardACL::MAX_SERIALISED_SIZE + 8];
  memcpy(buf, good, len); buf[0] ^= 1;   check_bad(buf, len);       // magic
  memcpy(buf, good, len); buf[4] = 99;   check_bad(buf, len);       // version
  memcpy(buf, good, len);                check_bad(buf, len - 1);   // truncated
  memcpy(buf, good, len); buf[len] = 0;  check_bad(buf, len + 1);   // trailing junk
  memcpy(buf, good, len); buf[6] = 200;  check_bad(buf, len);       // count too big
  memcpy(buf, good, len); buf[4] = 2;    check_bad(buf, len);       // old v2 file is not migrated
  // v3 entry at offset 7: hop[3] | hop_len(10) | kind(11) | src(12) | dst(13) | flags(14) | limits(15)
  memcpy(buf, good, len); buf[10] = 7;   check_bad(buf, len);       // bad hop_len
  memcpy(buf, good, len); buf[10] = 0; buf[14] = 3; check_bad(buf, len);  // all-wildcard entry
  memcpy(buf, good, len); buf[11] = 5;   check_bad(buf, len);       // unknown kind
  memcpy(buf, good, len); buf[11] = ACL_KIND_TYPE; buf[12] = 0x10; check_bad(buf, len);  // payload type > 15
  memcpy(buf, good, len); buf[11] = ACL_KIND_GRP; check_bad(buf, len);   // grp rule with a src
  memcpy(buf, good, len); buf[14] = 0x80; check_bad(buf, len);      // unknown flag
  memcpy(buf, good, len); buf[14] = ACL_FLAG_HOP_ZERO; check_bad(buf, len);  // zero-hop with hop bytes
  check_bad(buf, 0);
  check_bad(nullptr, 0);
}

TEST(ForwardACL, CliEdgeCases) {
  ForwardACL acl;
  char reply[160];
  EXPECT_FALSE(acl.handleCommand("list 1", reply)); EXPECT_STREQ(reply, "(empty)");
  EXPECT_FALSE(acl.handleCommand("list 0", reply)); EXPECT_STREQ(reply, "ERR: no such page");
  EXPECT_FALSE(acl.handleCommand("list -1", reply)); EXPECT_STREQ(reply, "ERR: no such page");
  EXPECT_FALSE(acl.handleCommand("list 2", reply)); EXPECT_STREQ(reply, "ERR: no such page");

  EXPECT_TRUE(acl.handleCommand("  add  c8 08 7d  ", reply)); EXPECT_STREQ(reply, "OK: 1");

  // over-long input is rejected, not truncated into a valid command
  std::string longcmd = std::string("add * 03 *") + std::string(60, ' ') + "junk";
  EXPECT_FALSE(acl.handleCommand(longcmd.c_str(), reply)); EXPECT_STREQ(reply, "ERR: command too long");
  EXPECT_EQ(acl.getCount(), 1);

  // index that would wrap to 1 when narrowed to int on 64-bit hosts
  EXPECT_FALSE(acl.handleCommand("del 4294967297", reply)); EXPECT_STREQ(reply, "ERR: no such entry");
  EXPECT_FALSE(acl.handleCommand("del -1", reply)); EXPECT_STREQ(reply, "ERR: no such entry");
  EXPECT_EQ(acl.getCount(), 1);
}

TEST(ForwardACL, HitsFollowEntriesOnDelAndClear) {
  Packet p = fromHex(CAPTURED);
  ForwardACL acl;
  char reply[160];
  acl.handleCommand("add bc * *", reply);
  acl.handleCommand("add c8 * *", reply);
  acl.handleCommand("on", reply);
  acl.shouldBlock(&p);
  acl.handleCommand("del 1", reply);
  EXPECT_EQ(acl.getHits(0), 1u);   // hit counter moved with its rule
  acl.handleCommand("clear", reply);
  acl.handleCommand("add * 08 *", reply);
  EXPECT_EQ(acl.getHits(0), 0u);   // new rule starts at zero
}

TEST(ForwardACL, WildcardHopMatchesZeroHopDirect) {
  Packet p = fromHex(CAPTURED);
  p.header = (p.header & ~PH_ROUTE_MASK) | ROUTE_TYPE_DIRECT;
  p.setPathHashSizeAndCount(1, 0);
  EXPECT_TRUE(blockedBy("*", "08", "7d", p));
  EXPECT_FALSE(blockedBy("c8", "08", "7d", p));
}

// ---- group rules (GRP_TXT / GRP_DATA), 3-byte hops, zero-hop ----

// the captured packet re-typed as a group message: payload[0] (0x7d) is then the channel hash
static Packet groupPacket(uint8_t type = PAYLOAD_TYPE_GRP_TXT) {
  Packet p = fromHex(CAPTURED);
  p.header = (p.header & ~(PH_TYPE_MASK << PH_TYPE_SHIFT)) | (type << PH_TYPE_SHIFT);
  return p;
}

static bool blockedByGrp(const char* hop, const char* chan, const Packet& p) {
  ForwardACL acl;
  std::string cmd = std::string("add grp ") + hop + " " + chan;
  char reply[160];
  EXPECT_TRUE(acl.handleCommand(cmd.c_str(), reply)) << reply;
  acl.setEnabled(true);
  return acl.shouldBlock(&p);
}

TEST(ForwardACLGroup, ChannelAndHopMatch) {
  for (uint8_t t : { PAYLOAD_TYPE_GRP_TXT, PAYLOAD_TYPE_GRP_DATA }) {
    Packet p = groupPacket(t);
    ASSERT_EQ(p.getPayloadType(), t);
    EXPECT_TRUE(blockedByGrp("c8", "7d", p)) << (int)t;
    EXPECT_TRUE(blockedByGrp("*", "7d", p)) << (int)t;
    EXPECT_TRUE(blockedByGrp("c8", "*", p)) << (int)t;
    EXPECT_TRUE(blockedByGrp("C8", "7D", p)) << (int)t;
    EXPECT_FALSE(blockedByGrp("bc", "7d", p)) << (int)t;   // 2nd hop, not the first
    EXPECT_FALSE(blockedByGrp("c8", "11", p)) << (int)t;   // other channel
    EXPECT_FALSE(blockedByGrp("0", "7d", p)) << (int)t;    // packet has been relayed
  }
}

TEST(ForwardACLGroup, KindsDoNotCrossMatch) {
  Packet dm = fromHex(CAPTURED);
  EXPECT_FALSE(blockedByGrp("c8", "7d", dm));
  EXPECT_FALSE(blockedByGrp("*", "7d", dm));
  Packet grp = groupPacket();
  EXPECT_FALSE(blockedBy("c8", "*", "*", grp));
  EXPECT_FALSE(blockedBy("*", "*", "7d", grp));
  // other payload types are never matched by group rules
  for (uint8_t t : { PAYLOAD_TYPE_ADVERT, PAYLOAD_TYPE_ACK, PAYLOAD_TYPE_ANON_REQ, PAYLOAD_TYPE_TRACE }) {
    Packet p = groupPacket(t);
    EXPECT_FALSE(blockedByGrp("c8", "*", p)) << (int)t;
  }
}

TEST(ForwardACLGroup, VersionAndShortPayload) {
  Packet p = groupPacket();
  p.payload_len = 0;
  EXPECT_FALSE(blockedByGrp("c8", "*", p));
  p = groupPacket();
  p.header |= (PAYLOAD_VER_2 << PH_VER_SHIFT);
  EXPECT_FALSE(blockedByGrp("c8", "7d", p));
}

TEST(ForwardACLGroup, DirectIgnoresHopRules) {
  Packet p = groupPacket();
  p.header = (p.header & ~PH_ROUTE_MASK) | ROUTE_TYPE_DIRECT;
  EXPECT_FALSE(blockedByGrp("c8", "7d", p));
  EXPECT_TRUE(blockedByGrp("*", "7d", p));
}

static void setPath3(Packet& p) {
  // 2 hops of 3-byte hashes: c8f2a1, bcd3e4
  p.setPathHashSizeAndCount(3, 2);
  const uint8_t path[] = { 0xc8, 0xf2, 0xa1, 0xbc, 0xd3, 0xe4 };
  memcpy(p.path, path, sizeof(path));
}

TEST(ForwardACLHop, ThreeByteHashFlood) {
  Packet dm = fromHex(CAPTURED);
  setPath3(dm);
  Packet grp = groupPacket();
  setPath3(grp);
  for (const char* hop : { "c8", "c8f2", "c8f2a1", "C8F2A1" }) {
    EXPECT_TRUE(blockedBy(hop, "08", "7d", dm)) << hop;
    EXPECT_TRUE(blockedByGrp(hop, "7d", grp)) << hop;
  }
  for (const char* hop : { "c9", "c8f3", "c8f2a2", "bcd3e4", "bc" }) {
    EXPECT_FALSE(blockedBy(hop, "08", "7d", dm)) << hop;
    EXPECT_FALSE(blockedByGrp(hop, "7d", grp)) << hop;
  }
}

TEST(ForwardACLHop, LongRuleCannotBeEvadedBySmallerHashSize) {
  // the originator picks the hash size; a 3-byte rule still matches on the overlapping prefix
  Packet p = groupPacket();                       // 1-byte path: c8 bc ...
  EXPECT_TRUE(blockedByGrp("c8f2a1", "7d", p));
  EXPECT_FALSE(blockedByGrp("c9f2a1", "7d", p));

  p.setPathHashSizeAndCount(2, 1);                // 2-byte path: c8f2
  p.path[0] = 0xc8; p.path[1] = 0xf2;
  EXPECT_TRUE(blockedByGrp("c8f2a1", "7d", p));
  EXPECT_FALSE(blockedByGrp("c8f3a1", "7d", p));

  Packet dm = fromHex(CAPTURED);                  // same for DM rules
  EXPECT_TRUE(blockedBy("c8f2a1", "08", "7d", dm));
  dm.setPathHashSizeAndCount(2, 1);
  dm.path[0] = 0xc8; dm.path[1] = 0xf2;
  EXPECT_TRUE(blockedBy("c8f2a1", "08", "7d", dm));
  EXPECT_FALSE(blockedBy("c8f3a1", "08", "7d", dm));
}

TEST(ForwardACLHop, ZeroHopMatchesOnlyUnrelayedFlood) {
  for (uint8_t sz : { 1, 2, 3 }) {
    Packet grp = groupPacket();
    grp.setPathHashSizeAndCount(sz, 0);
    EXPECT_TRUE(blockedByGrp("0", "7d", grp)) << (int)sz;
    EXPECT_TRUE(blockedByGrp("0", "*", grp)) << (int)sz;
    EXPECT_FALSE(blockedByGrp("0", "11", grp)) << (int)sz;
    EXPECT_FALSE(blockedByGrp("c8", "7d", grp)) << (int)sz;   // no first hop to match

    Packet dm = fromHex(CAPTURED);
    dm.setPathHashSizeAndCount(sz, 0);
    EXPECT_TRUE(blockedBy("0", "08", "7d", dm)) << (int)sz;
    EXPECT_TRUE(blockedBy("0", "*", "*", dm)) << (int)sz;
    EXPECT_FALSE(blockedBy("0", "09", "*", dm)) << (int)sz;
  }
  // relayed flood: zero-hop rule doesn't apply
  EXPECT_FALSE(blockedByGrp("0", "7d", groupPacket()));
  EXPECT_FALSE(blockedBy("0", "08", "7d", fromHex(CAPTURED)));

  // direct packets never match zero-hop rules
  Packet d = groupPacket();
  d.header = (d.header & ~PH_ROUTE_MASK) | ROUTE_TYPE_DIRECT;
  d.setPathHashSizeAndCount(1, 0);
  EXPECT_FALSE(blockedByGrp("0", "7d", d));

  // transport flood counts as flood
  std::string hex = std::string("08") + "11223344" + (CAPTURED + 2);
  Packet tf = fromHex(hex.c_str());
  tf.setPathHashSizeAndCount(1, 0);
  EXPECT_TRUE(blockedBy("0", "08", "7d", tf));
}

TEST(ForwardACLCli, GroupCommands) {
  ForwardACL acl;
  char reply[160];
  EXPECT_FALSE(acl.handleCommand("add grp c8", reply)); EXPECT_STREQ(reply, "ERR: usage acl add grp <hop> <chan> [h1-3] [>N]");
  EXPECT_FALSE(acl.handleCommand("add grp c8 7d 01", reply)); EXPECT_STREQ(reply, "ERR: usage acl add grp <hop> <chan> [h1-3] [>N]");
  EXPECT_FALSE(acl.handleCommand("add grp", reply)); EXPECT_STREQ(reply, "ERR: usage acl add grp <hop> <chan> [h1-3] [>N]");
  EXPECT_FALSE(acl.handleCommand("add c8 7d", reply)); EXPECT_STREQ(reply, "ERR: usage acl add <hop> <src> <dst> [h1-3] [>N] | add grp ... | add anon ... | add advert ... | add type ...");
  EXPECT_FALSE(acl.handleCommand("add grp zz 7d", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add grp c8 7dd", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add grp c8f2a1b3 7d", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add grp 00 7", reply)); EXPECT_STREQ(reply, "ERR: bad hex");
  EXPECT_FALSE(acl.handleCommand("add grp * *", reply)); EXPECT_STREQ(reply, "ERR: all-wildcard rule");
  EXPECT_EQ(acl.getCount(), 0);

  EXPECT_TRUE(acl.handleCommand("add grp c8 7d", reply)); EXPECT_STREQ(reply, "OK: 1");
  EXPECT_FALSE(acl.handleCommand("add grp C8 7D", reply)); EXPECT_STREQ(reply, "ERR: duplicate");
  EXPECT_TRUE(acl.handleCommand("add c8 * 7d", reply)); EXPECT_STREQ(reply, "OK: 2");   // DM rule, not a dup
  EXPECT_TRUE(acl.handleCommand("add 0 * *", reply)); EXPECT_STREQ(reply, "OK: 3");
  EXPECT_TRUE(acl.handleCommand("add grp 0 *", reply)); EXPECT_STREQ(reply, "OK: 4");
  EXPECT_FALSE(acl.handleCommand("add grp 0 *", reply)); EXPECT_STREQ(reply, "ERR: duplicate");
  EXPECT_TRUE(acl.handleCommand("add grp 00 *", reply)); EXPECT_STREQ(reply, "OK: 5");  // hop hash 00 != zero-hop
  EXPECT_TRUE(acl.handleCommand("add c8f2a1 08 *", reply)); EXPECT_STREQ(reply, "OK: 6");

  acl.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:grp c8/#7d h=0\n2:c8/*/7d h=0\n3:0/*/* h=0\n4:grp 0/#* h=0\n(page 1/2)");
  acl.handleCommand("list 2", reply);
  EXPECT_STREQ(reply, "5:grp 00/#* h=0\n6:c8f2a1/08/* h=0\n(page 2/2)");
}

TEST(ForwardACLFile, RoundTripV3) {
  ForwardACL acl;
  char reply[160];
  acl.handleCommand("add grp c8f2a1 7d", reply);
  acl.handleCommand("add grp 0 *", reply);
  acl.handleCommand("add 0 08 *", reply);
  acl.handleCommand("add c8f2a1 * 7d", reply);
  uint8_t buf[ForwardACL::MAX_SERIALISED_SIZE];
  size_t len = acl.serialise(buf, sizeof(buf));
  EXPECT_EQ(len, ForwardACL::HEADER_SIZE + 4 * ForwardACL::ENTRY_SIZE);
  EXPECT_EQ(buf[4], 3);   // file version

  ForwardACL b;
  ASSERT_TRUE(b.deserialise(buf, len));
  EXPECT_FALSE(b.isEnabled());
  b.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:grp c8f2a1/#7d h=0\n2:grp 0/#* h=0\n3:0/08/* h=0\n4:c8f2a1/*/7d h=0");
}

TEST(ForwardACLGroup, MoreCoverage) {
  // upper-case keyword
  {
    ForwardACL acl;
    char reply[160];
    EXPECT_TRUE(acl.handleCommand("add GRP c8 7d", reply)); EXPECT_STREQ(reply, "OK: 1");
    acl.handleCommand("list", reply);
    EXPECT_STREQ(reply, "1:grp c8/#7d h=0");
  }
  // GRP_DATA with 3-byte and zero-hop paths
  Packet p = groupPacket(PAYLOAD_TYPE_GRP_DATA);
  setPath3(p);
  EXPECT_TRUE(blockedByGrp("c8f2a1", "7d", p));
  EXPECT_FALSE(blockedByGrp("c8f2a2", "7d", p));
  p.setPathHashSizeAndCount(2, 0);
  EXPECT_TRUE(blockedByGrp("0", "7d", p));
  // group rules on TRANSPORT_FLOOD
  std::string hex = std::string("08") + "11223344" + (CAPTURED + 2);
  Packet tf = fromHex(hex.c_str());
  tf.header = (tf.header & ~(PH_TYPE_MASK << PH_TYPE_SHIFT)) | (PAYLOAD_TYPE_GRP_TXT << PH_TYPE_SHIFT);
  ASSERT_EQ(tf.getRouteType(), ROUTE_TYPE_TRANSPORT_FLOOD);
  EXPECT_TRUE(blockedByGrp("c8", "7d", tf));
  EXPECT_FALSE(blockedByGrp("0", "7d", tf));
  tf.setPathHashSizeAndCount(1, 0);
  EXPECT_TRUE(blockedByGrp("0", "7d", tf));
  // min_len boundary: 1-byte payload is enough for a channel rule
  Packet one = groupPacket();
  one.payload_len = 1;
  EXPECT_TRUE(blockedByGrp("c8", "7d", one));
}

TEST(ForwardACLFile, UnusedBytesCanonicalised) {
  // v3 grp entry with junk in hop[1..2] (hop_len 1), src and dst (DST_ANY)
  const uint8_t v3[] = {
    'F', 'A', 'C', 'L', 3, 0, 1,
    0xc8, 0xaa, 0xbb, 1, ACL_KIND_GRP, 0x55, 0x66, ACL_FLAG_SRC_ANY | ACL_FLAG_DST_ANY, 0x41,
  };
  ForwardACL acl;
  ASSERT_TRUE(acl.deserialise(v3, sizeof(v3)));
  const AclEntry* e = acl.getEntry(0);
  EXPECT_EQ(e->hop[1], 0); EXPECT_EQ(e->hop[2], 0); EXPECT_EQ(e->src, 0); EXPECT_EQ(e->dst, 0);
  uint8_t buf[ForwardACL::MAX_SERIALISED_SIZE];
  size_t len = acl.serialise(buf, sizeof(buf));
  const uint8_t expect[] = {
    'F', 'A', 'C', 'L', 3, 0, 1,
    0xc8, 0x00, 0x00, 1, ACL_KIND_GRP, 0x00, 0x00, ACL_FLAG_SRC_ANY | ACL_FLAG_DST_ANY, 0x41,
  };
  ASSERT_EQ(len, sizeof(expect));
  EXPECT_EQ(memcmp(buf, expect, len), 0);
}


// ---- type rules, '>N' minimum hops, hN path hash size ----

// header-only packet: 'route' ROUTE_TYPE_*, payload type 't', 'hops' path hashes of 'size' bytes.
// The first hop is c8 / c8f2 / c8f2a1 (by size); payload is the captured DM's (dest 7d, src 08).
static Packet makePkt(uint8_t route, uint8_t t, uint8_t size, uint8_t hops, uint8_t first = 0xc8) {
  Packet p = fromHex(CAPTURED);
  p.header = route | (t << PH_TYPE_SHIFT);
  p.setPathHashSizeAndCount(size, hops);
  const uint8_t lead[3] = { first, 0xf2, 0xa1 };
  for (int i = 0; i < hops * size; i++) p.path[i] = i < size ? lead[i] : 0x11;
  return p;
}

static bool blockedByCmd(const char* cmd, const Packet& p) {
  ForwardACL acl;
  char reply[160];
  EXPECT_TRUE(acl.handleCommand(cmd, reply)) << cmd << " -> " << reply;
  acl.setEnabled(true);
  return acl.shouldBlock(&p);
}

static std::string addReply(ForwardACL& acl, const char* cmd) {
  char reply[160];
  acl.handleCommand(cmd, reply);
  return reply;
}

TEST(ForwardACLType, EveryPayloadType) {
  const char* names[16] = { "req", "resp", "txt", "ack", "advert", "grptxt", "grpdata", "anonreq",
                            "path", "trace", "multi", "ctrl", "0x0c", "0x0d", "0x0e", "raw" };
  for (int t = 0; t < 16; t++) {
    std::string cmd = std::string("add type ") + names[t] + " flood c8";
    for (int u = 0; u < 16; u++) {
      Packet p = makePkt(ROUTE_TYPE_FLOOD, u, 1, 3);
      EXPECT_EQ(blockedByCmd(cmd.c_str(), p), t == u) << cmd << " vs type " << u;
    }
  }
  // a type rule reads only the header, so even an empty payload matches
  Packet p = makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_MULTIPART, 1, 2);
  p.payload_len = 0;
  EXPECT_TRUE(blockedByCmd("add type multi flood c8", p));
  // payload type as hex
  EXPECT_TRUE(blockedByCmd("add type 0x2 flood c8", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 2)));
  EXPECT_TRUE(blockedByCmd("add type 02 flood c8", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 2)));
  EXPECT_TRUE(blockedByCmd("add TYPE TXT FLOOD C8", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 2)));
}

TEST(ForwardACLType, RouteTokens) {
  const uint8_t routes[4] = { ROUTE_TYPE_TRANSPORT_FLOOD, ROUTE_TYPE_FLOOD, ROUTE_TYPE_DIRECT, ROUTE_TYPE_TRANSPORT_DIRECT };
  for (uint8_t r : routes) {
    Packet p = makePkt(r, PAYLOAD_TYPE_TXT_MSG, 1, 3);
    bool flood = r == ROUTE_TYPE_FLOOD || r == ROUTE_TYPE_TRANSPORT_FLOOD;
    EXPECT_EQ(blockedByCmd("add type txt flood", p), flood) << (int)r;
    EXPECT_EQ(blockedByCmd("add type txt direct", p), !flood) << (int)r;
    EXPECT_TRUE(blockedByCmd("add type txt *", p)) << (int)r;
    EXPECT_EQ(blockedByCmd("add type txt * c8", p), flood) << (int)r;   // a hop only applies to floods
  }
}

TEST(ForwardACLType, HopZeroAndPrefix) {
  EXPECT_TRUE(blockedByCmd("add type grptxt flood 0", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 1, 0)));
  EXPECT_FALSE(blockedByCmd("add type grptxt flood 0", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 1, 1)));
  EXPECT_TRUE(blockedByCmd("add type grptxt flood c8f2", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 2, 3)));
  EXPECT_TRUE(blockedByCmd("add type grptxt flood c8f2", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 1, 3)));
  EXPECT_FALSE(blockedByCmd("add type grptxt flood c8f3", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_GRP_TXT, 2, 3)));
}

TEST(ForwardACLLimits, MinHopsOnTypeRules) {
  for (uint8_t hops = 0; hops <= 8; hops++) {
    Packet p = makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, hops);
    EXPECT_EQ(blockedByCmd("add type txt flood * >4", p), hops > 4) << (int)hops;
  }
  Packet d = makePkt(ROUTE_TYPE_DIRECT, PAYLOAD_TYPE_TXT_MSG, 1, 9);
  EXPECT_FALSE(blockedByCmd("add type txt * * >4", d));   // direct packets never match '>N'
  Packet tf = makePkt(ROUTE_TYPE_TRANSPORT_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 9);
  EXPECT_TRUE(blockedByCmd("add type txt flood * >4", tf));
  EXPECT_TRUE(blockedByCmd("add type txt flood * >63", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 63)) == false);
}

TEST(ForwardACLLimits, MinHopsOnGroupAndPairRules) {
  // channel d1, first relayed by b5
  auto d1 = [](uint8_t first, uint8_t hops, uint8_t route = ROUTE_TYPE_FLOOD) {
    Packet p = makePkt(route, PAYLOAD_TYPE_GRP_TXT, 1, hops, first);
    p.payload[0] = 0xd1;
    return p;
  };
  EXPECT_FALSE(blockedByCmd("add grp b5 d1 >6", d1(0xb5, 6)));
  EXPECT_TRUE(blockedByCmd("add grp b5 d1 >6", d1(0xb5, 7)));
  EXPECT_TRUE(blockedByCmd("add grp b5 d1 >6", d1(0xb5, 29)));
  EXPECT_FALSE(blockedByCmd("add grp b5 d1 >6", d1(0xd2, 12)));
  EXPECT_TRUE(blockedByCmd("add grp * d1 >6", d1(0xd2, 12)));
  EXPECT_FALSE(blockedByCmd("add grp * d1 >6", d1(0xd2, 12, ROUTE_TYPE_DIRECT)));
  Packet other = d1(0xb5, 12);
  other.payload[0] = 0xd2;
  EXPECT_FALSE(blockedByCmd("add grp b5 d1 >6", other));

  // pair rules
  EXPECT_FALSE(blockedByCmd("add c8 08 * >3", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 3)));
  EXPECT_TRUE(blockedByCmd("add c8 08 * >3", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 4)));
  EXPECT_FALSE(blockedByCmd("add * 08 7d >3", makePkt(ROUTE_TYPE_DIRECT, PAYLOAD_TYPE_TXT_MSG, 1, 9)));
}

TEST(ForwardACLLimits, HashSize) {
  auto d1 = [](uint8_t size, uint8_t hops, uint8_t route = ROUTE_TYPE_FLOOD) {
    Packet p = makePkt(route, PAYLOAD_TYPE_GRP_TXT, size, hops, 0xb5);
    p.payload[0] = 0xd1;
    return p;
  };
  EXPECT_TRUE(blockedByCmd("add grp * d1 h1", d1(1, 3)));
  EXPECT_FALSE(blockedByCmd("add grp * d1 h1", d1(2, 3)));
  EXPECT_FALSE(blockedByCmd("add grp * d1 h1", d1(3, 3)));
  EXPECT_TRUE(blockedByCmd("add grp * d1 h3", d1(3, 3)));
  for (uint8_t size = 1; size <= 3; size++) EXPECT_TRUE(blockedByCmd("add grp * d1", d1(size, 3)));   // no hN: any size

  // h1 >6 needs both
  EXPECT_TRUE(blockedByCmd("add grp * d1 h1 >6", d1(1, 7)));
  EXPECT_FALSE(blockedByCmd("add grp * d1 h1 >6", d1(1, 6)));
  EXPECT_FALSE(blockedByCmd("add grp * d1 h1 >6", d1(2, 7)));

  // with a first hop: a 2-byte rule prefix-matches 1-byte paths unless pinned with h2
  EXPECT_TRUE(blockedByCmd("add c8f2 08 7d", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 3)));
  EXPECT_FALSE(blockedByCmd("add c8f2 08 7d h2", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 1, 3)));
  EXPECT_TRUE(blockedByCmd("add c8f2 08 7d h2", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 2, 3)));

  // hash size also applies to direct packets (the sender sets it either way)
  EXPECT_TRUE(blockedByCmd("add * 08 7d h1", makePkt(ROUTE_TYPE_DIRECT, PAYLOAD_TYPE_TXT_MSG, 1, 2)));
  EXPECT_FALSE(blockedByCmd("add * 08 7d h1", makePkt(ROUTE_TYPE_DIRECT, PAYLOAD_TYPE_TXT_MSG, 2, 2)));
  EXPECT_TRUE(blockedByCmd("add type txt flood * h2", makePkt(ROUTE_TYPE_FLOOD, PAYLOAD_TYPE_TXT_MSG, 2, 0)));
}

TEST(ForwardACLCli, ParserRefusals) {
  ForwardACL acl;
  // all-wildcard, with or without limits
  EXPECT_EQ(addReply(acl, "add type * *"), "ERR: all-wildcard rule");
  EXPECT_EQ(addReply(acl, "add type * * h1"), "ERR: all-wildcard rule");
  EXPECT_EQ(addReply(acl, "add grp * * >3"), "ERR: all-wildcard rule");
  EXPECT_EQ(addReply(acl, "add grp * * h1"), "ERR: all-wildcard rule");
  EXPECT_EQ(addReply(acl, "add * * * h2 >3"), "ERR: all-wildcard rule");
  // core traffic needs a hop or '>N'; a hash size alone doesn't count
  for (const char* cmd : { "add type ack flood", "add type ack * h1", "add type advert flood", "add type path *",
                           "add type trace direct h3", "add type * flood", "add type * direct h1" }) {
    EXPECT_EQ(addReply(acl, cmd), "ERR: too broad, add a hop or >N") << cmd;
  }
  EXPECT_EQ(acl.getCount(), 0);
  EXPECT_EQ(addReply(acl, "add type advert flood c8"), "OK: 1");
  EXPECT_EQ(addReply(acl, "add type path flood * >2"), "OK: 2");
  EXPECT_EQ(addReply(acl, "add type * * c8"), "OK: 3");
  EXPECT_EQ(addReply(acl, "add type * * >3"), "OK: 4");
  EXPECT_EQ(addReply(acl, "add type ack flood 0"), "OK: 5");
  // bad payload type, route and limits
  for (const char* cmd : { "add type 0x10 flood c8", "add type foo flood c8", "add type txt anyflood c8",
                           "add type txt tflood c8", "add type 0x flood c8", "add type 1f flood c8" }) {
    EXPECT_EQ(addReply(acl, cmd), "ERR: bad payload type or route") << cmd;
  }
  EXPECT_EQ(addReply(acl, "add type txt flood zz"), "ERR: bad hex");
  const char* usage_type = "ERR: usage acl add type <payload> <route> [<hop>] [h1-3] [>N]";
  for (const char* cmd : { "add type txt", "add type txt flood c8 h0", "add type txt flood c8 h4", "add type txt flood c8 h1 h1",
                           "add type txt flood c8 >3 h1", "add type txt flood c8 >3 >4", "add type txt flood c8 >0",
                           "add type txt flood c8 >64", "add type txt flood c8 >x", "add type txt flood c8 >-1",
                           "add type txt flood c8 >03", "add type txt flood c8 > 3", "add type txt flood c8 h1 c8" }) {
    EXPECT_EQ(addReply(acl, cmd), usage_type) << cmd;
  }
  EXPECT_EQ(addReply(acl, "add grp c8 d1 h1 >6 x"), "ERR: usage acl add grp <hop> <chan> [h1-3] [>N]");
  EXPECT_EQ(addReply(acl, "add c8 08 7d h5"), "ERR: usage acl add <hop> <src> <dst> [h1-3] [>N] | add grp ... | add anon ... | add advert ... | add type ...");
  EXPECT_EQ(acl.getCount(), 5);
  // limits are part of a rule's identity
  EXPECT_EQ(addReply(acl, "add grp b5 d1"), "OK: 6");
  EXPECT_EQ(addReply(acl, "add grp b5 d1 >6"), "OK: 7");
  EXPECT_EQ(addReply(acl, "add grp b5 d1 h1 >6"), "OK: 8");
  EXPECT_EQ(addReply(acl, "add grp B5 D1 H1 >6"), "ERR: duplicate");
  EXPECT_EQ(addReply(acl, "add type txt flood c8 >63"), "OK: 9");
}

TEST(ForwardACLCli, DirectRouteWarning) {
  ForwardACL acl;
  EXPECT_EQ(addReply(acl, "add type txt direct"), "OK: 1 (warn: direct routes)");
  EXPECT_EQ(addReply(acl, "add type txt *"), "OK: 2 (warn: direct routes)");
  EXPECT_EQ(addReply(acl, "add type multi * h1"), "OK: 3 (warn: direct routes)");
  EXPECT_EQ(addReply(acl, "add type txt * c8"), "OK: 4");          // a hop only matches floods
  EXPECT_EQ(addReply(acl, "add type txt direct >2"), "OK: 5");     // '>N' only matches floods
  EXPECT_EQ(addReply(acl, "add type txt flood"), "OK: 6");
  EXPECT_EQ(addReply(acl, "add * 08 *"), "OK: 7");                 // DM rules: unchanged behaviour
}

TEST(ForwardACLCli, ListFormats) {
  ForwardACL acl;
  addReply(acl, "add grp * d1 h1 >6");
  addReply(acl, "add c8 08 * h2");
  addReply(acl, "add type txt flood * h1 >4");
  addReply(acl, "add type 0x0c * c8");
  char reply[160];
  acl.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:grp */#d1/h1/>6 h=0\n2:c8/08/*/h2 h=0\n3:type txt/flood/*/h1/>4 h=0\n4:type 0x0c/*/c8 h=0");
  addReply(acl, "add type anonreq direct c8f2a1 h3 >63");
  acl.handleCommand("list 2", reply);
  EXPECT_STREQ(reply, "5:type anonreq/direct/c8f2a1/h3/>63 h=0\n(page 2/2)");
}

TEST(ForwardACLCli, ListPagingWithLongTypeRules) {
  ForwardACL acl;
  char reply[200];
  const char* payloads[] = { "anonreq", "grpdata", "grptxt", "advert", "multi", "trace", "resp", "path" };
  int n = 0;
  for (int i = 0; n < FWD_ACL_MAX_ENTRIES; i++) {
    char cmd[64];
    sprintf(cmd, "add type %s %s %02x%02x%02x h%d >%d", payloads[i % 8], (i & 1) ? "direct" : "flood",
            i, i, i, 1 + i % 3, 40 + i % 24);
    ASSERT_TRUE(acl.handleCommand(cmd, reply)) << cmd << " -> " << reply;
    n++;
  }
  int seen = 0, pages = 0;
  for (int pg = 1; ; pg++) {
    char cmd[16];
    sprintf(cmd, "list %d", pg);
    acl.handleCommand(cmd, reply);
    if (strcmp(reply, "ERR: no such page") == 0) break;
    pages++;
    int lines = 1;
    for (const char* c = reply; *c; c++) if (*c == '\n') lines++;
    int entries = strstr(reply, "(page ") ? lines - 1 : lines;
    seen += entries;
    // +3 for a companion 'XX|' prefix, +9 per entry for "h=0" growing to "h=4294967295"
    EXPECT_LT(strlen(reply) + 3 + 9 * entries, 160u) << reply;
  }
  EXPECT_EQ(seen, FWD_ACL_MAX_ENTRIES);
  EXPECT_GT(pages, (FWD_ACL_MAX_ENTRIES + FWD_ACL_LIST_PAGE - 1) / FWD_ACL_LIST_PAGE);   // long lines -> fewer per page
}

TEST(ForwardACLFile, RoundTripLimitsOnEveryKind) {
  ForwardACL acl;
  char reply[160];
  int n = 0;
  for (int size = 0; size <= 3; size++) {
    for (int hops : { 0, 1, 6, 63 }) {
      std::string lim = (size ? " h" + std::to_string(size) : std::string()) + (hops ? " >" + std::to_string(hops) : std::string());
      char hop[8];
      sprintf(hop, "%02x", n);
      ASSERT_TRUE(acl.handleCommand(("add " + std::string(hop) + " 08 7d" + lim).c_str(), reply)) << reply;
      ASSERT_TRUE(acl.handleCommand(("add grp " + std::string(hop) + " d1" + lim).c_str(), reply)) << reply;
      n++;
    }
  }
  ASSERT_EQ(acl.getCount(), 32);
  acl.handleCommand("clear", reply);
  for (int i = 0; i < 16; i++) {
    char cmd[64];
    sprintf(cmd, "add type txt %s c8 h%d >%d", (i & 1) ? "direct" : "flood", 1 + i % 3, 1 + i * 4);
    ASSERT_TRUE(acl.handleCommand(cmd, reply)) << reply;
    sprintf(cmd, "add grp %02x d1 >%d", i, 63 - i);
    ASSERT_TRUE(acl.handleCommand(cmd, reply)) << reply;
  }
  acl.handleCommand("on", reply);
  uint8_t buf[ForwardACL::MAX_SERIALISED_SIZE];
  size_t len = acl.serialise(buf, sizeof(buf));
  ASSERT_EQ(len, ForwardACL::HEADER_SIZE + 32 * ForwardACL::ENTRY_SIZE);
  EXPECT_EQ(buf[4], 3);
  ForwardACL b;
  ASSERT_TRUE(b.deserialise(buf, len));
  EXPECT_TRUE(b.isEnabled());
  for (int i = 0; i < 32; i++) {
    EXPECT_EQ(memcmp(acl.getEntry(i), b.getEntry(i), sizeof(AclEntry)), 0) << i;
  }
  uint8_t again[ForwardACL::MAX_SERIALISED_SIZE];
  ASSERT_EQ(b.serialise(again, sizeof(again)), len);
  EXPECT_EQ(memcmp(buf, again, len), 0);
}

TEST(ForwardACLFile, OldFilesAreDropped) {
  // v1 and v2 files from earlier builds are not migrated: the ACL starts empty and off
  const uint8_t v1[] = { 'F', 'A', 'C', 'L', 1, 1, 1, 0xc8, 0x00, 1, 0x08, 0x7d, 0 };
  const uint8_t v2[] = { 'F', 'A', 'C', 'L', 2, 1, 1, 0xc8, 0x00, 0x00, 1, ACL_KIND_DM, 0x08, 0x7d, 0 };
  for (auto& f : { std::vector<uint8_t>(v1, v1 + sizeof(v1)), std::vector<uint8_t>(v2, v2 + sizeof(v2)) }) {
    ForwardACL acl;
    EXPECT_FALSE(acl.deserialise(f.data(), f.size()));
    EXPECT_EQ(acl.getCount(), 0);
    EXPECT_FALSE(acl.isEnabled());
  }
  // a v3 file with a too-broad or all-wildcard type rule is rejected too
  const uint8_t broad[] = { 'F', 'A', 'C', 'L', 3, 1, 1, 0, 0, 0, 0, ACL_KIND_TYPE, PAYLOAD_TYPE_ACK, ACL_ROUTE_FLOOD, 0, 0x40 };
  const uint8_t wild[]  = { 'F', 'A', 'C', 'L', 3, 1, 1, 0, 0, 0, 0, ACL_KIND_TYPE, 0, 0, ACL_FLAG_SRC_ANY | ACL_FLAG_DST_ANY, 0x40 };
  const uint8_t route[] = { 'F', 'A', 'C', 'L', 3, 1, 1, 0xc8, 0, 0, 1, ACL_KIND_TYPE, PAYLOAD_TYPE_TXT_MSG, 2, 0, 0 };
  for (auto& f : { std::vector<uint8_t>(broad, broad + sizeof(broad)), std::vector<uint8_t>(wild, wild + sizeof(wild)),
                   std::vector<uint8_t>(route, route + sizeof(route)) }) {
    ForwardACL acl;
    EXPECT_FALSE(acl.deserialise(f.data(), f.size()));
    EXPECT_EQ(acl.getCount(), 0);
  }
}

// ---- anon rules (ANON_REQ): dest hash, then the sender's full public key ----

// as sent on the wire: dest hash(1) | sender pub_key(32) | MAC(2) | one cipher block(16)
static Packet anonPacket(uint8_t src, uint8_t dst, uint8_t route = ROUTE_TYPE_FLOOD, uint8_t size = 1, uint8_t hops = 3) {
  Packet p = makePkt(route, PAYLOAD_TYPE_ANON_REQ, size, hops);
  memset(p.payload, 0xee, sizeof(p.payload));
  p.payload[0] = dst;
  p.payload[1] = src;
  p.payload_len = 1 + PUB_KEY_SIZE + 2 + 16;
  return p;
}

TEST(ForwardACLAnon, BlocksOnlyThatSenderAndDestination) {
  ForwardACL acl;
  EXPECT_EQ(addReply(acl, "add anon c8 08 7d"), "OK: 1");
  acl.setEnabled(true);
  Packet hit = anonPacket(0x08, 0x7d), other_src = anonPacket(0x09, 0x7d), other_dst = anonPacket(0x08, 0x7e);
  Packet swapped = anonPacket(0x7d, 0x08);
  EXPECT_TRUE(acl.shouldBlock(&hit));
  EXPECT_FALSE(acl.shouldBlock(&other_src));   // another sender behind the same first hop
  EXPECT_FALSE(acl.shouldBlock(&other_dst));
  EXPECT_FALSE(acl.shouldBlock(&swapped));
  EXPECT_EQ(acl.getHits(0), 1u);

  EXPECT_TRUE(blockedByCmd("add ANON * 08 *", hit));
  EXPECT_FALSE(blockedByCmd("add anon * 08 *", other_src));
  EXPECT_TRUE(blockedByCmd("add anon * * 7d", other_src));
  EXPECT_TRUE(blockedByCmd("add anon c8 * *", other_src));
  EXPECT_FALSE(blockedByCmd("add anon c9 08 7d", hit));
}

TEST(ForwardACLAnon, KindsDoNotCrossMatch) {
  // rules written before anon rules existed must not start blocking logins
  Packet anon = anonPacket(0x08, 0x7d);
  for (const char* cmd : { "add c8 08 7d", "add c8 * *", "add * 08 *", "add grp c8 7d", "add grp c8 *" }) {
    EXPECT_FALSE(blockedByCmd(cmd, anon)) << cmd;
  }
  for (int t = 0; t < 16; t++) {
    Packet p = anonPacket(0x08, 0x7d);
    p.header = ROUTE_TYPE_FLOOD | (t << PH_TYPE_SHIFT);
    EXPECT_EQ(blockedByCmd("add anon c8 08 7d", p), t == PAYLOAD_TYPE_ANON_REQ) << t;
  }
}

TEST(ForwardACLAnon, HopLimitsAndRoutes) {
  EXPECT_TRUE(blockedByCmd("add anon 0 08 7d", anonPacket(0x08, 0x7d, ROUTE_TYPE_FLOOD, 1, 0)));
  EXPECT_FALSE(blockedByCmd("add anon 0 08 7d", anonPacket(0x08, 0x7d)));
  EXPECT_TRUE(blockedByCmd("add anon c8f2a1 08 7d h3", anonPacket(0x08, 0x7d, ROUTE_TYPE_FLOOD, 3)));
  EXPECT_FALSE(blockedByCmd("add anon c8f2a1 08 7d h3", anonPacket(0x08, 0x7d, ROUTE_TYPE_FLOOD, 1)));
  EXPECT_FALSE(blockedByCmd("add anon * 08 7d >3", anonPacket(0x08, 0x7d, ROUTE_TYPE_FLOOD, 1, 3)));
  EXPECT_TRUE(blockedByCmd("add anon * 08 7d >3", anonPacket(0x08, 0x7d, ROUTE_TYPE_FLOOD, 1, 4)));
  EXPECT_TRUE(blockedByCmd("add anon c8 08 7d", anonPacket(0x08, 0x7d, ROUTE_TYPE_TRANSPORT_FLOOD)));
  // direct: like DM rules, only without a hop or '>N'
  EXPECT_TRUE(blockedByCmd("add anon * 08 7d", anonPacket(0x08, 0x7d, ROUTE_TYPE_DIRECT)));
  EXPECT_FALSE(blockedByCmd("add anon c8 08 7d", anonPacket(0x08, 0x7d, ROUTE_TYPE_DIRECT)));
}

TEST(ForwardACLAnon, VersionAndShortPayload) {
  Packet p = anonPacket(0x08, 0x7d);
  p.payload_len = 1 + PUB_KEY_SIZE;
  EXPECT_TRUE(blockedByCmd("add anon c8 08 7d", p));
  p.payload_len--;   // truncated public key
  EXPECT_FALSE(blockedByCmd("add anon c8 08 7d", p));
  p = anonPacket(0x08, 0x7d);
  p.header |= (PAYLOAD_VER_2 << PH_VER_SHIFT);
  EXPECT_FALSE(blockedByCmd("add anon c8 08 7d", p));
}

TEST(ForwardACLAnon, CliListAndRoundTrip) {
  ForwardACL acl;
  const char* usage = "ERR: usage acl add anon <hop> <src> <dst> [h1-3] [>N]";
  for (const char* cmd : { "add anon", "add anon c8 08", "add anon c8 08 7d h4", "add anon c8 08 7d >3 h1" }) {
    EXPECT_EQ(addReply(acl, cmd), usage) << cmd;
  }
  EXPECT_EQ(addReply(acl, "add anon zz 08 7d"), "ERR: bad hex");
  EXPECT_EQ(addReply(acl, "add anon c8 0808 7d"), "ERR: bad hex");
  EXPECT_EQ(addReply(acl, "add anon * * *"), "ERR: all-wildcard rule");
  EXPECT_EQ(addReply(acl, "add anon * * * h1 >3"), "ERR: all-wildcard rule");

  EXPECT_EQ(addReply(acl, "add c8 08 7d"), "OK: 1");
  EXPECT_EQ(addReply(acl, "add anon c8 08 7d"), "OK: 2");   // not a duplicate of the DM rule
  EXPECT_EQ(addReply(acl, "add anon C8 08 7D"), "ERR: duplicate");
  EXPECT_EQ(addReply(acl, "add anon c8f2a1 * 7d h3 >63"), "OK: 3");

  uint8_t buf[ForwardACL::MAX_SERIALISED_SIZE];
  size_t len = acl.serialise(buf, sizeof(buf));
  EXPECT_EQ(buf[4], 3);   // same file version: existing rules survive the update
  ForwardACL b;
  ASSERT_TRUE(b.deserialise(buf, len));
  char reply[160];
  b.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:c8/08/7d h=0\n2:anon c8/08/7d h=0\n3:anon c8f2a1/*/7d/h3/>63 h=0");
}

// ---- advert rules (ADVERT): advertiser's public key prefix ----

// as sent on the wire: pub_key(32) | timestamp(4) | signature(64) | app data
static Packet advertPacket(uint8_t k0, uint8_t k1, uint8_t k2, uint8_t route = ROUTE_TYPE_FLOOD, uint8_t size = 1, uint8_t hops = 7) {
  Packet p = makePkt(route, PAYLOAD_TYPE_ADVERT, size, hops);
  memset(p.payload, 0xee, sizeof(p.payload));
  p.payload[0] = k0;
  p.payload[1] = k1;
  p.payload[2] = k2;
  p.payload_len = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE + 10;
  return p;
}

TEST(ForwardACLAdvert, PrefixLengths) {
  Packet hit = advertPacket(0xf0, 0xc9, 0xe7);
  Packet same1 = advertPacket(0xf0, 0x11, 0xe7), same2 = advertPacket(0xf0, 0xc9, 0x11), other = advertPacket(0xf1, 0xc9, 0xe7);
  for (const char* cmd : { "add advert f0", "add advert f0c9", "add advert f0c9e7", "add ADVERT F0C9E7" }) {
    EXPECT_TRUE(blockedByCmd(cmd, hit)) << cmd;
    EXPECT_FALSE(blockedByCmd(cmd, other)) << cmd;
  }
  EXPECT_TRUE(blockedByCmd("add advert f0", same1));      // 1 byte: collateral
  EXPECT_FALSE(blockedByCmd("add advert f0c9", same1));
  EXPECT_TRUE(blockedByCmd("add advert f0c9", same2));
  EXPECT_FALSE(blockedByCmd("add advert f0c9e7", same2));
}

TEST(ForwardACLAdvert, PrefixIsNotAFirstHop) {
  // the first path entry is c8 / c8f2a1 and plays no part, whatever the path hash size
  EXPECT_FALSE(blockedByCmd("add advert c8", advertPacket(0xf0, 0xc9, 0xe7)));
  EXPECT_FALSE(blockedByCmd("add advert c8f2a1", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_FLOOD, 3)));
  EXPECT_FALSE(blockedByCmd("add advert f0c9e7", advertPacket(0xf0, 0x11, 0x22, ROUTE_TYPE_FLOOD, 1)));
}

TEST(ForwardACLAdvert, HopLimitsAndRoutes) {
  EXPECT_FALSE(blockedByCmd("add advert f0c9e7 >3", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_FLOOD, 1, 3)));
  EXPECT_TRUE(blockedByCmd("add advert f0c9e7 >3", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_FLOOD, 1, 4)));
  EXPECT_TRUE(blockedByCmd("add advert f0c9e7", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_FLOOD, 1, 0)));
  EXPECT_TRUE(blockedByCmd("add advert f0c9e7", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_TRANSPORT_FLOOD)));
  EXPECT_TRUE(blockedByCmd("add advert f0c9e7", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_DIRECT)));
  EXPECT_FALSE(blockedByCmd("add advert f0c9e7 >3", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_DIRECT)));
  EXPECT_TRUE(blockedByCmd("add advert f0c9e7 h2", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_FLOOD, 2)));
  EXPECT_FALSE(blockedByCmd("add advert f0c9e7 h2", advertPacket(0xf0, 0xc9, 0xe7, ROUTE_TYPE_FLOOD, 1)));
}

TEST(ForwardACLAdvert, OnlyValidAdverts) {
  for (uint8_t t = 0; t < 16; t++) {
    Packet p = advertPacket(0xf0, 0xc9, 0xe7);
    p.header = ROUTE_TYPE_FLOOD | (t << PH_TYPE_SHIFT);
    EXPECT_EQ(blockedByCmd("add advert f0c9e7", p), t == PAYLOAD_TYPE_ADVERT) << (int)t;
  }
  Packet p = advertPacket(0xf0, 0xc9, 0xe7);
  for (const char* cmd : { "add * f0 *", "add anon * f0 *", "add grp * f0" }) EXPECT_FALSE(blockedByCmd(cmd, p)) << cmd;
  p.header |= PAYLOAD_VER_2 << PH_VER_SHIFT;
  EXPECT_FALSE(blockedByCmd("add advert f0c9e7", p));
  p = advertPacket(0xf0, 0xc9, 0xe7);
  p.payload_len = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE;      // no app data: still a valid advert
  EXPECT_TRUE(blockedByCmd("add advert f0c9e7", p));
  p.payload_len--;
  EXPECT_FALSE(blockedByCmd("add advert f0c9e7", p));
}

TEST(ForwardACLAdvert, CliListAndRoundTrip) {
  ForwardACL acl;
  const char* usage = "ERR: usage acl add advert <key prefix> [h1-3] [>N]";
  for (const char* cmd : { "add advert", "add advert f0 h4", "add advert f0 >3 h1", "add advert f0 c8" }) {
    EXPECT_EQ(addReply(acl, cmd), usage) << cmd;
  }
  for (const char* cmd : { "add advert *", "add advert 0", "add advert f0c", "add advert zz", "add advert f0c9e7f4", "add advert >3" }) {
    EXPECT_EQ(addReply(acl, cmd), "ERR: bad key prefix, use 2, 4 or 6 hex chars") << cmd;
  }
  EXPECT_EQ(acl.getCount(), 0);
  EXPECT_EQ(addReply(acl, "add c8 08 7d"), "OK: 1");
  EXPECT_EQ(addReply(acl, "add advert f0c9e7 >3"), "OK: 2");
  EXPECT_EQ(addReply(acl, "add advert F0C9E7 >3"), "ERR: duplicate");
  EXPECT_EQ(addReply(acl, "add advert f0"), "OK: 3");
  acl.setEnabled(true);

  uint8_t buf[ForwardACL::MAX_SERIALISED_SIZE];
  size_t len = acl.serialise(buf, sizeof(buf));
  EXPECT_EQ(buf[4], 3);   // same file version: existing rules survive the update
  ForwardACL b;
  ASSERT_TRUE(b.deserialise(buf, len));
  EXPECT_TRUE(b.isEnabled());
  char reply[160];
  b.handleCommand("list", reply);
  EXPECT_STREQ(reply, "1:c8/08/7d h=0\n2:advert f0c9e7/>3 h=0\n3:advert f0 h=0");

  // entry 2 starts at offset 16: hop[3] | hop_len(19) | kind(20) | src(21) | dst(22) | flags(23)
  uint8_t bad[ForwardACL::MAX_SERIALISED_SIZE];
  memcpy(bad, buf, len); bad[19] = 0; EXPECT_FALSE(b.deserialise(bad, len));   // no prefix
  memcpy(bad, buf, len); bad[23] = 0; EXPECT_FALSE(b.deserialise(bad, len));   // src/dst conditions
}

int main(int argc, char** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
