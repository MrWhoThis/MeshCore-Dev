#pragma once

// Forwarding ACL (blocklist) for the repeater.
//
// Rules stop this repeater from RE-TRANSMITTING matching packets. Local processing
// (e.g. this node being the destination) is never affected; only forwarding is suppressed.
//
// This file and ForwardACL.cpp only depend on Packet.h, so the matching, CLI parsing and
// (de)serialisation logic can be unit-tested natively without radio hardware or a filesystem.

#include <stdint.h>
#include <stddef.h>
#include <Packet.h>

#ifndef FWD_ACL_MAX_ENTRIES
  #define FWD_ACL_MAX_ENTRIES   32
#endif

#define FWD_ACL_FILE          "/fwd_acl"
#define FWD_ACL_LEGACY_DEFAULTS_FILE "/fwd_acl_def"   // left by older builds' FWD_ACL_DEFAULTS; deleted at boot
#define FWD_ACL_LIST_PAGE     4      // most entries per 'acl list' reply (fewer when long lines would overflow)
#define FWD_ACL_REPLY_MAX     160    // CLI reply buffer size, including the terminating NUL
#define FWD_ACL_MAX_HOP_LEN   3      // path hashes are 1..3 bytes (size 4 is reserved)

#define ACL_FLAG_SRC_ANY      0x01   // src (payload type, for ACL_KIND_TYPE) is wildcard (always set for ACL_KIND_GRP and _ADVERT)
#define ACL_FLAG_DST_ANY      0x02   // dst (channel for ACL_KIND_GRP, route for ACL_KIND_TYPE) is wildcard (always set for _ADVERT)
#define ACL_FLAG_HOP_ZERO     0x04   // hop '0': flood packet heard straight from its originator (empty path)

#define ACL_KIND_DM           0      // REQ / RESPONSE / TXT_MSG / PATH: match on dst/src hashes
#define ACL_KIND_GRP          1      // GRP_TXT / GRP_DATA: 'dst' holds the channel hash, 'src' unused
#define ACL_KIND_TYPE         2      // any payload: 'src' holds the payload type, 'dst' the route (ACL_ROUTE_*)
#define ACL_KIND_ANON         3      // ANON_REQ: match on dst hash and first byte of the sender's public key
#define ACL_KIND_ADVERT       4      // ADVERT: 'hop' holds the first 1..3 bytes of the advertiser's public key

#define ACL_ROUTE_FLOOD       0      // plain or transport (region-scoped) flood
#define ACL_ROUTE_DIRECT      1      // plain or transport direct

// 'limits' byte, same split as a packet's path length byte:
//   low 6 bits  = minimum hops: match only flood packets relayed MORE than this many times (0 = no limit)
//   top 2 bits  = path hash size to match: 0 = any, 1..3 = that many bytes per path hash
#define ACL_LIMIT_HOPS_MASK   0x3F
#define ACL_LIMIT_SIZE_SHIFT  6

struct AclEntry {
  uint8_t hop[FWD_ACL_MAX_HOP_LEN];   // first path hash, or public key prefix for ACL_KIND_ADVERT
  uint8_t hop_len;   // 0 = wildcard (or zero-hop, see ACL_FLAG_HOP_ZERO), 1..3 = prefix length in bytes
  uint8_t kind;      // ACL_KIND_*
  uint8_t src;       // src hash, or payload type for ACL_KIND_TYPE
  uint8_t dst;       // dest hash, channel hash for ACL_KIND_GRP, or ACL_ROUTE_* for ACL_KIND_TYPE
  uint8_t flags;     // ACL_FLAG_*
  uint8_t limits;    // minimum hops and path hash size, see ACL_LIMIT_*

  uint8_t minHops() const { return limits & ACL_LIMIT_HOPS_MASK; }
  uint8_t hashSize() const { return limits >> ACL_LIMIT_SIZE_SHIFT; }
};

// Pure match function: true if every non-wildcard field of 'e' matches 'pkt'.
bool aclMatches(const AclEntry& e, const mesh::Packet* pkt);

class ForwardACL {
  AclEntry _entries[FWD_ACL_MAX_ENTRIES];
  uint32_t _hits[FWD_ACL_MAX_ENTRIES];   // RAM only, never persisted (avoids flash wear)
  uint8_t  _count;
  bool     _enabled;

  int pageCount() const;
  int pageEnd(int start) const;    // index just past the last entry of the page starting at 'start'
  int pageStart(int page) const;   // 1-based page -> index of its first entry, -1 if no such page

public:
  // serialised format: magic(4) | version(1) | enabled(1) | count(1) | count * entry
  //   v3 entry (9): hop[3] | hop_len | kind | src | dst | flags | limits
  // Older versions (1 and 2) are not read: such a file loads as an empty, disabled ACL.
  static const size_t HEADER_SIZE = 7;
  static const size_t ENTRY_SIZE = 9;
  static const size_t MAX_SERIALISED_SIZE = HEADER_SIZE + ENTRY_SIZE * FWD_ACL_MAX_ENTRIES;

  ForwardACL() { reset(); }

  void reset();  // empty + disabled

  bool isEnabled() const { return _enabled; }
  void setEnabled(bool en) { _enabled = en; }
  int  getCount() const { return _count; }
  const AclEntry* getEntry(int idx) const { return (idx >= 0 && idx < _count) ? &_entries[idx] : NULL; }
  uint32_t getHits(int idx) const { return (idx >= 0 && idx < _count) ? _hits[idx] : 0; }
  uint32_t getTotalHits() const;
  void resetHits();

  // returns 0-based index of first matching rule, or -1 (ignores the enabled switch)
  int findMatch(const mesh::Packet* pkt) const;

  // true if the packet must NOT be forwarded (ACL enabled and a rule matched). Counts the hit.
  bool shouldBlock(const mesh::Packet* pkt);

  // returns new 1-based index, or one of the negative ADD_ERR_ codes
  enum { ADD_ERR_FULL = -1, ADD_ERR_DUPLICATE = -2, ADD_ERR_INVALID = -3, ADD_ERR_TOO_BROAD = -4 };
  int add(const AclEntry& e);
  bool remove(int idx1);   // 1-based, compacts the list
  void clear() { _count = 0; }

  size_t serialise(uint8_t* buf, size_t buf_len) const;   // returns bytes written, 0 if buf too small
  bool deserialise(const uint8_t* buf, size_t len);        // on any error: reset() and return false

  // 'args' is the text after "acl" (may be empty, max 63 chars). Writes a reply (< FWD_ACL_REPLY_MAX bytes).
  // Returns true if persisted state changed, i.e. the caller must save.
  bool handleCommand(const char* args, char* reply);

  static bool parseEntry(const char* hop, const char* src, const char* dst, AclEntry& out);
  static bool parseAnonEntry(const char* hop, const char* src, const char* dst, AclEntry& out);
  static bool parseGroupEntry(const char* hop, const char* chan, AclEntry& out);
  static bool parseAdvertEntry(const char* prefix, AclEntry& out);   // 1..3 bytes of hex, no wildcard
  static bool parseTypeEntry(const char* payload, const char* route, const char* hop, AclEntry& out);  // hop may be NULL
  // optional "h1".."h3" then ">N" (1..63), in that order, each at most once; adds them to out.limits
  static bool parseLimits(char* const* argv, int argc, AclEntry& out);

  // true if a type rule (no hop, no '>N') can match direct packets: 'acl add' warns about these
  static bool matchesDirectRoutes(const AclEntry& e);

  // e.g. "c8/08/7d", "c8f2a1/*/7d/h1", "grp c8/#11/>6", "anon c8/08/7d", "advert f0c9e7/>3", "type txt/flood/*/h1/>4". 'dest' needs FORMAT_MAX bytes.
  static const size_t FORMAT_MAX = 40;
  static void formatEntry(const AclEntry& e, char* dest);
};
