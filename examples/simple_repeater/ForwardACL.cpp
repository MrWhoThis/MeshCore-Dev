#include "ForwardACL.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

static const uint8_t FWD_ACL_MAGIC[4] = { 'F', 'A', 'C', 'L' };
#define FWD_ACL_FILE_VERSION     3

// payload type names for type rules, indexed by PAYLOAD_TYPE_* (NULL = no name, shown as hex)
static const char* const PAYLOAD_NAMES[16] = {
  "req", "resp", "txt", "ack", "advert", "grptxt", "grpdata", "anonreq",
  "path", "trace", "multi", "ctrl", NULL, NULL, NULL, "raw",
};

static bool isNoHop(const AclEntry& e) {   // hop '*' (neither a hash nor zero-hop)
  return e.hop_len == 0 && !(e.flags & ACL_FLAG_HOP_ZERO);
}

// A rule that matches (nearly) everything of its kind. Refused whatever hash size it carries.
// DM, anon and group rules need a hop, src or dst/channel; type rules need a payload, route, hop or '>N'.
static bool isWildcardAll(const AclEntry& e) {
  if (!isNoHop(e) || !(e.flags & ACL_FLAG_SRC_ANY) || !(e.flags & ACL_FLAG_DST_ANY)) return false;
  if (e.kind == ACL_KIND_TYPE) return e.minHops() == 0;
  return true;
}

// Type rules on traffic every node relies on (acks, returned paths, adverts, traces, or every
// payload type) must be narrowed by a first hop or '>N'. A hash size alone doesn't count.
static bool isTooBroad(const AclEntry& e) {
  if (e.kind != ACL_KIND_TYPE) return false;
  if (!isNoHop(e) || e.minHops() > 0) return false;
  if (e.flags & ACL_FLAG_SRC_ANY) return true;
  return e.src == PAYLOAD_TYPE_ACK || e.src == PAYLOAD_TYPE_PATH
      || e.src == PAYLOAD_TYPE_ADVERT || e.src == PAYLOAD_TYPE_TRACE;
}

static bool isValidEntry(const AclEntry& e) {
  if (e.hop_len > FWD_ACL_MAX_HOP_LEN) return false;
  if (e.flags & ~(ACL_FLAG_SRC_ANY | ACL_FLAG_DST_ANY | ACL_FLAG_HOP_ZERO)) return false;
  if ((e.flags & ACL_FLAG_HOP_ZERO) && e.hop_len != 0) return false;
  if (e.kind == ACL_KIND_GRP && !(e.flags & ACL_FLAG_SRC_ANY)) return false;   // group packets carry no src
  if (e.kind == ACL_KIND_ADVERT) {   // a key prefix and nothing else
    if (e.hop_len == 0 || e.flags != (ACL_FLAG_SRC_ANY | ACL_FLAG_DST_ANY)) return false;
  } else if (e.kind == ACL_KIND_TYPE) {
    if (!(e.flags & ACL_FLAG_SRC_ANY) && e.src > PH_TYPE_MASK) return false;
    if (!(e.flags & ACL_FLAG_DST_ANY) && e.dst != ACL_ROUTE_FLOOD && e.dst != ACL_ROUTE_DIRECT) return false;
  } else if (e.kind != ACL_KIND_DM && e.kind != ACL_KIND_GRP && e.kind != ACL_KIND_ANON) {
    return false;
  }
  return !isWildcardAll(e) && !isTooBroad(e);
}

bool aclMatches(const AclEntry& e, const mesh::Packet* pkt) {
  if (isWildcardAll(e)) return false;   // never block everything (defensive, CLI rejects these)

  if (e.kind == ACL_KIND_ADVERT) {
    // cleartext payload: public key(32) | timestamp(4) | signature(64) | app data
    if (pkt->getPayloadType() != PAYLOAD_TYPE_ADVERT) return false;
    if (pkt->getPayloadVer() != PAYLOAD_VER_1) return false;
    if (pkt->payload_len < PUB_KEY_SIZE + 4 + SIGNATURE_SIZE) return false;
    if (e.hop_len == 0 || memcmp(pkt->payload, e.hop, e.hop_len) != 0) return false;
  } else if (e.kind == ACL_KIND_TYPE) {
    // only header fields: payload type and route
    if (!(e.flags & ACL_FLAG_SRC_ANY) && pkt->getPayloadType() != e.src) return false;
    if (!(e.flags & ACL_FLAG_DST_ANY)) {
      if (e.dst == ACL_ROUTE_FLOOD && !pkt->isRouteFlood()) return false;
      if (e.dst == ACL_ROUTE_DIRECT && !pkt->isRouteDirect()) return false;
    }
  } else {
    // DM kinds: cleartext dest/src hashes at payload[0] / payload[1]
    // ANON kind: cleartext dest hash at payload[0], then the sender's full public key (its first
    //            byte is the sender's hash, so payload[1] is the src here too)
    // GRP kind: cleartext channel hash at payload[0], sender is encrypted
    uint8_t min_len;
    switch (pkt->getPayloadType()) {
      case PAYLOAD_TYPE_REQ:
      case PAYLOAD_TYPE_RESPONSE:
      case PAYLOAD_TYPE_TXT_MSG:
      case PAYLOAD_TYPE_PATH:
        if (e.kind != ACL_KIND_DM) return false;
        min_len = 2;
        break;
      case PAYLOAD_TYPE_ANON_REQ:
        if (e.kind != ACL_KIND_ANON) return false;
        min_len = 1 + PUB_KEY_SIZE;
        break;
      case PAYLOAD_TYPE_GRP_TXT:
      case PAYLOAD_TYPE_GRP_DATA:
        if (e.kind != ACL_KIND_GRP) return false;
        min_len = 1;
        break;
      default:
        return false;
    }
    if (pkt->getPayloadVer() != PAYLOAD_VER_1) return false;   // future versions may change hash layout
    if (pkt->payload_len < min_len) return false;

    if (!(e.flags & ACL_FLAG_DST_ANY) && pkt->payload[0] != e.dst) return false;
    if (!(e.flags & ACL_FLAG_SRC_ANY) && pkt->payload[1] != e.src) return false;
  }

  if (e.kind == ACL_KIND_ADVERT) {
    // 'hop' was the key prefix, there is no first-hop condition
  } else if (e.flags & ACL_FLAG_HOP_ZERO) {
    // heard straight from the originator: flood packet nobody has relayed yet
    if (!pkt->isRouteFlood()) return false;
    if (pkt->getPathHashCount() != 0) return false;
  } else if (e.hop_len > 0) {
    // for DIRECT packets 'path' is the route ahead, not behind, so a hop rule can't apply
    if (!pkt->isRouteFlood()) return false;
    if (pkt->getPathHashCount() == 0) return false;   // straight from originator, no first hop
    // The originator chooses the path hash size (1..3 bytes), so compare the overlapping prefix.
    // A longer rule therefore still matches when the sender drops to a smaller hash size
    // (it can't be evaded that way), at the cost of also matching other nodes sharing that prefix.
    // A hash size condition (h1..h3) pins the rule to one size.
    uint8_t n = pkt->getPathHashSize();
    if (e.hop_len < n) n = e.hop_len;
    if (memcmp(pkt->path, e.hop, n) != 0) return false;   // prefix match on the first path entry
  }

  // hash size: set by the sender for flood and direct packets alike (top 2 bits of path_len)
  if (e.hashSize() != 0 && pkt->getPathHashSize() != e.hashSize()) return false;

  // minimum hops: flood packets that have been relayed MORE than this many times
  if (e.minHops() > 0) {
    if (!pkt->isRouteFlood()) return false;
    if (pkt->getPathHashCount() <= e.minHops()) return false;
  }
  return true;
}

void ForwardACL::reset() {
  _count = 0;
  _enabled = false;
  memset(_entries, 0, sizeof(_entries));
  memset(_hits, 0, sizeof(_hits));
}

uint32_t ForwardACL::getTotalHits() const {
  uint32_t total = 0;
  for (int i = 0; i < _count; i++) total += _hits[i];
  return total;
}

void ForwardACL::resetHits() {
  memset(_hits, 0, sizeof(_hits));
}

int ForwardACL::findMatch(const mesh::Packet* pkt) const {
  for (int i = 0; i < _count; i++) {
    if (aclMatches(_entries[i], pkt)) return i;
  }
  return -1;
}

bool ForwardACL::shouldBlock(const mesh::Packet* pkt) {
  if (!_enabled || _count == 0) return false;
  int i = findMatch(pkt);
  if (i < 0) return false;
  _hits[i]++;
  return true;
}

static bool sameEntry(const AclEntry& a, const AclEntry& b) {
  if (a.kind != b.kind || a.hop_len != b.hop_len || a.flags != b.flags || a.limits != b.limits) return false;
  if (a.hop_len > 0 && memcmp(a.hop, b.hop, a.hop_len) != 0) return false;
  if (!(a.flags & ACL_FLAG_SRC_ANY) && a.src != b.src) return false;
  if (!(a.flags & ACL_FLAG_DST_ANY) && a.dst != b.dst) return false;
  return true;
}

int ForwardACL::add(const AclEntry& e) {
  if (!isValidEntry(e)) return (isTooBroad(e) && !isWildcardAll(e)) ? ADD_ERR_TOO_BROAD : ADD_ERR_INVALID;
  for (int i = 0; i < _count; i++) {
    if (sameEntry(_entries[i], e)) return ADD_ERR_DUPLICATE;
  }
  if (_count >= FWD_ACL_MAX_ENTRIES) return ADD_ERR_FULL;
  _entries[_count] = e;
  _hits[_count] = 0;
  _count++;
  return _count;
}

bool ForwardACL::remove(int idx1) {
  if (idx1 < 1 || idx1 > _count) return false;
  for (int i = idx1 - 1; i < _count - 1; i++) {
    _entries[i] = _entries[i + 1];
    _hits[i] = _hits[i + 1];
  }
  _count--;
  _hits[_count] = 0;
  return true;
}

size_t ForwardACL::serialise(uint8_t* buf, size_t buf_len) const {
  size_t len = HEADER_SIZE + ENTRY_SIZE * _count;
  if (buf_len < len) return 0;
  uint8_t* p = buf;
  memcpy(p, FWD_ACL_MAGIC, 4); p += 4;
  *p++ = FWD_ACL_FILE_VERSION;
  *p++ = _enabled ? 1 : 0;
  *p++ = _count;
  for (int i = 0; i < _count; i++) {
    const AclEntry& e = _entries[i];
    *p++ = e.hop[0];
    *p++ = e.hop[1];
    *p++ = e.hop[2];
    *p++ = e.hop_len;
    *p++ = e.kind;
    *p++ = e.src;
    *p++ = e.dst;
    *p++ = e.flags;
    *p++ = e.limits;
  }
  return len;
}

bool ForwardACL::deserialise(const uint8_t* buf, size_t len) {
  reset();
  if (buf == NULL || len < HEADER_SIZE) return false;
  if (memcmp(buf, FWD_ACL_MAGIC, 4) != 0) return false;
  if (buf[4] != FWD_ACL_FILE_VERSION) return false;   // older files are dropped, not migrated
  uint8_t enabled = buf[5];
  uint8_t count = buf[6];
  if (enabled > 1 || count > FWD_ACL_MAX_ENTRIES) return false;
  if (len != HEADER_SIZE + ENTRY_SIZE * (size_t)count) return false;

  const uint8_t* p = &buf[HEADER_SIZE];
  for (int i = 0; i < count; i++) {
    AclEntry e;
    memset(&e, 0, sizeof(e));
    e.hop[0] = *p++;
    e.hop[1] = *p++;
    e.hop[2] = *p++;
    e.hop_len = *p++;
    e.kind = *p++;
    e.src = *p++;
    e.dst = *p++;
    e.flags = *p++;
    e.limits = *p++;
    if (!isValidEntry(e)) { reset(); return false; }
    // canonicalise: zero bytes that have no meaning for this entry, so they're never written back
    for (int k = e.hop_len; k < FWD_ACL_MAX_HOP_LEN; k++) e.hop[k] = 0;
    if (e.flags & ACL_FLAG_SRC_ANY) e.src = 0;
    if (e.flags & ACL_FLAG_DST_ANY) e.dst = 0;
    _entries[i] = e;
  }
  _count = count;
  _enabled = enabled != 0;
  return true;
}

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

// parses exactly 'n' bytes (2*n hex chars, case-insensitive), nothing more
static bool parseHexExact(const char* s, uint8_t* dest, int n) {
  if ((int)strlen(s) != n * 2) return false;
  for (int i = 0; i < n; i++) {
    int hi = hexNibble(s[i * 2]), lo = hexNibble(s[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    dest[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

static bool equalsIgnoreCase(const char* a, const char* b) {
  for (; *a && *b; a++, b++) {
    char ca = *a, cb = *b;
    if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
    if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
    if (ca != cb) return false;
  }
  return *a == 0 && *b == 0;
}

// '*' = any, '0' = zero hops (straight from originator), or 1..3 bytes of hex
static bool parseHop(const char* hop, AclEntry& out) {
  if (strcmp(hop, "*") == 0) return true;
  if (strcmp(hop, "0") == 0) { out.flags |= ACL_FLAG_HOP_ZERO; return true; }
  for (int n = 1; n <= FWD_ACL_MAX_HOP_LEN; n++) {
    if (parseHexExact(hop, out.hop, n)) { out.hop_len = n; return true; }
  }
  return false;
}

bool ForwardACL::parseGroupEntry(const char* hop, const char* chan, AclEntry& out) {
  memset(&out, 0, sizeof(out));
  out.kind = ACL_KIND_GRP;
  out.flags |= ACL_FLAG_SRC_ANY;
  if (!parseHop(hop, out)) return false;
  if (strcmp(chan, "*") == 0) {
    out.flags |= ACL_FLAG_DST_ANY;
  } else if (!parseHexExact(chan, &out.dst, 1)) {
    return false;
  }
  return true;
}

bool ForwardACL::parseEntry(const char* hop, const char* src, const char* dst, AclEntry& out) {
  memset(&out, 0, sizeof(out));
  out.kind = ACL_KIND_DM;
  if (!parseHop(hop, out)) return false;
  if (strcmp(src, "*") == 0) {
    out.flags |= ACL_FLAG_SRC_ANY;
  } else if (!parseHexExact(src, &out.src, 1)) {
    return false;
  }
  if (strcmp(dst, "*") == 0) {
    out.flags |= ACL_FLAG_DST_ANY;
  } else if (!parseHexExact(dst, &out.dst, 1)) {
    return false;
  }
  return true;
}

// same fields as a DM rule, but only for anonymous requests
bool ForwardACL::parseAnonEntry(const char* hop, const char* src, const char* dst, AclEntry& out) {
  if (!parseEntry(hop, src, dst, out)) return false;
  out.kind = ACL_KIND_ANON;
  return true;
}

bool ForwardACL::parseAdvertEntry(const char* prefix, AclEntry& out) {
  memset(&out, 0, sizeof(out));
  out.kind = ACL_KIND_ADVERT;
  out.flags = ACL_FLAG_SRC_ANY | ACL_FLAG_DST_ANY;
  for (int n = 1; n <= FWD_ACL_MAX_HOP_LEN; n++) {
    if (parseHexExact(prefix, out.hop, n)) { out.hop_len = n; return true; }
  }
  return false;
}

// payload name, "0xN" / "0xNN", or two hex digits; value 0..15
static bool parsePayloadType(const char* s, uint8_t& out) {
  for (int i = 0; i < 16; i++) {
    if (PAYLOAD_NAMES[i] && equalsIgnoreCase(s, PAYLOAD_NAMES[i])) { out = (uint8_t)i; return true; }
  }
  const char* hex = s;
  if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
    hex = s + 2;
    if (strlen(hex) == 1) {
      int v = hexNibble(hex[0]);
      if (v < 0) return false;
      out = (uint8_t)v;
      return true;
    }
  }
  uint8_t v;
  if (!parseHexExact(hex, &v, 1) || v > PH_TYPE_MASK) return false;
  out = v;
  return true;
}

bool ForwardACL::parseTypeEntry(const char* payload, const char* route, const char* hop, AclEntry& out) {
  memset(&out, 0, sizeof(out));
  out.kind = ACL_KIND_TYPE;
  if (strcmp(payload, "*") == 0) {
    out.flags |= ACL_FLAG_SRC_ANY;
  } else if (!parsePayloadType(payload, out.src)) {
    return false;
  }
  if (strcmp(route, "*") == 0) {
    out.flags |= ACL_FLAG_DST_ANY;
  } else if (equalsIgnoreCase(route, "flood")) {
    out.dst = ACL_ROUTE_FLOOD;
  } else if (equalsIgnoreCase(route, "direct")) {
    out.dst = ACL_ROUTE_DIRECT;
  } else {
    return false;
  }
  return hop == NULL || parseHop(hop, out);
}

static bool isHashSizeToken(const char* s) {
  return (s[0] | 0x20) == 'h' && s[1] >= '1' && s[1] <= '3' && s[2] == 0;
}

static bool isMinHopsToken(const char* s) {
  return s[0] == '>';
}

bool ForwardACL::parseLimits(char* const* argv, int argc, AclEntry& out) {
  int i = 0;
  if (i < argc && isHashSizeToken(argv[i])) {
    out.limits |= (uint8_t)((argv[i][1] - '0') << ACL_LIMIT_SIZE_SHIFT);
    i++;
  }
  if (i < argc && isMinHopsToken(argv[i])) {
    const char* num = argv[i] + 1;
    if (*num < '1' || *num > '9') return false;   // digits only, no sign, no leading zero
    char* end;
    long n = strtol(num, &end, 10);
    if (*end != 0 || n < 1 || n > ACL_LIMIT_HOPS_MASK) return false;
    out.limits |= (uint8_t)n;
    i++;
  }
  return i == argc;   // anything else (unknown, repeated or out of order) is an error
}

bool ForwardACL::matchesDirectRoutes(const AclEntry& e) {
  if (e.kind != ACL_KIND_TYPE) return false;
  if (!(e.flags & ACL_FLAG_DST_ANY) && e.dst == ACL_ROUTE_FLOOD) return false;
  return isNoHop(e) && e.minHops() == 0;   // hop and '>N' only ever match floods
}

static void formatHop(const AclEntry& e, char* hop) {
  if (e.flags & ACL_FLAG_HOP_ZERO) {
    strcpy(hop, "0");
  } else if (e.hop_len == 0) {
    strcpy(hop, "*");
  } else {
    char* hp = hop;
    for (int i = 0; i < e.hop_len && i < FWD_ACL_MAX_HOP_LEN; i++) hp += sprintf(hp, "%02x", e.hop[i]);
  }
}

void ForwardACL::formatEntry(const AclEntry& e, char* dest) {
  char hop[2 * FWD_ACL_MAX_HOP_LEN + 1], src[8], dst[8];
  formatHop(e, hop);
  char* d = dest;
  if (e.kind == ACL_KIND_ADVERT) {
    d += sprintf(d, "advert %s", hop);
  } else if (e.kind == ACL_KIND_TYPE) {
    if (e.flags & ACL_FLAG_SRC_ANY) strcpy(src, "*");
    else if (e.src < 16 && PAYLOAD_NAMES[e.src]) strcpy(src, PAYLOAD_NAMES[e.src]);
    else sprintf(src, "0x%02x", e.src);
    const char* route = (e.flags & ACL_FLAG_DST_ANY) ? "*" : (e.dst == ACL_ROUTE_DIRECT ? "direct" : "flood");
    d += sprintf(d, "type %s/%s/%s", src, route, hop);
  } else {
    if (e.flags & ACL_FLAG_SRC_ANY) strcpy(src, "*"); else sprintf(src, "%02x", e.src);
    if (e.flags & ACL_FLAG_DST_ANY) strcpy(dst, "*"); else sprintf(dst, "%02x", e.dst);
    if (e.kind == ACL_KIND_GRP) {
      d += sprintf(d, "grp %s/#%s", hop, dst);
    } else {
      d += sprintf(d, "%s%s/%s/%s", e.kind == ACL_KIND_ANON ? "anon " : "", hop, src, dst);
    }
  }
  if (e.hashSize()) d += sprintf(d, "/h%d", e.hashSize());
  if (e.minHops()) sprintf(d, "/>%d", e.minHops());
}

// ---- 'acl list' paging ----
// Lines are sized for the widest hit counter, so page boundaries don't move as hits grow.
#define LIST_HITS_MAX     13   // " h=4294967295"
#define LIST_INDEX_MAX    3    // "32:"
#define LIST_FOOTER_MAX   13   // "\n(page 32/32)"
#define LIST_PREFIX_MAX   3    // room for a companion app's 'XX|' prefix
#define LIST_BUDGET       (FWD_ACL_REPLY_MAX - 1 - LIST_PREFIX_MAX - LIST_FOOTER_MAX)

static int lineMax(const AclEntry& e) {
  char ent[ForwardACL::FORMAT_MAX];
  ForwardACL::formatEntry(e, ent);
  return LIST_INDEX_MAX + (int)strlen(ent) + LIST_HITS_MAX;
}

int ForwardACL::pageEnd(int start) const {
  int used = 0, i = start;
  while (i < _count && i - start < FWD_ACL_LIST_PAGE) {
    int need = lineMax(_entries[i]) + (i > start ? 1 : 0);   // +1 for the newline before it
    if (i > start && used + need > LIST_BUDGET) break;
    used += need;
    i++;
  }
  return i;
}

int ForwardACL::pageStart(int page) const {
  int start = 0;
  for (int pg = 1; start < _count; pg++) {
    if (pg == page) return start;
    start = pageEnd(start);
  }
  return -1;
}

int ForwardACL::pageCount() const {
  int pages = 0;
  for (int start = 0; start < _count; start = pageEnd(start)) pages++;
  return pages;
}

// splits 'buf' in place on spaces, returns number of tokens
static int tokenise(char* buf, char* argv[], int max_args) {
  int n = 0;
  char* p = buf;
  while (*p && n < max_args) {
    while (*p == ' ') p++;
    if (*p == 0) break;
    argv[n++] = p;
    while (*p && *p != ' ') p++;
    if (*p) *p++ = 0;
  }
  while (*p == ' ') p++;
  if (*p) return -1;   // too many args
  return n;
}

static bool isGrpKeyword(const char* s) {   // case-insensitive "grp"
  return equalsIgnoreCase(s, "grp");
}

static bool isAnonKeyword(const char* s) {  // case-insensitive "anon"
  return equalsIgnoreCase(s, "anon");
}

static bool isTypeKeyword(const char* s) {  // case-insensitive "type"
  return equalsIgnoreCase(s, "type");
}

static bool isAdvertKeyword(const char* s) {  // case-insensitive "advert"
  return equalsIgnoreCase(s, "advert");
}

#define USAGE_DM   "ERR: usage acl add <hop> <src> <dst> [h1-3] [>N] | add grp ... | add anon ... | add advert ... | add type ..."
#define USAGE_ANON "ERR: usage acl add anon <hop> <src> <dst> [h1-3] [>N]"
#define USAGE_ADVERT "ERR: usage acl add advert <key prefix> [h1-3] [>N]"
#define USAGE_GRP  "ERR: usage acl add grp <hop> <chan> [h1-3] [>N]"
#define USAGE_TYPE "ERR: usage acl add type <payload> <route> [<hop>] [h1-3] [>N]"

static bool isLimitToken(const char* s) {
  return isHashSizeToken(s) || isMinHopsToken(s);
}

bool ForwardACL::handleCommand(const char* args, char* reply) {
  char buf[64];
  if (args == NULL) args = "";
  if (strlen(args) >= sizeof(buf)) {   // reject rather than silently truncate
    strcpy(reply, "ERR: command too long");
    return false;
  }
  strcpy(buf, args);
  char* argv[7];
  int argc = tokenise(buf, argv, 7);

  if (argc <= 0) {
    strcpy(reply, "ERR: usage acl add|del|list|clear|on|off|status|reset");
    return false;
  }
  const char* cmd = argv[0];

  if (strcmp(cmd, "add") == 0) {
    AclEntry e;
    if (argc >= 2 && isTypeKeyword(argv[1])) {
      // add type <payload> <route> [<hop>] [hN] [>N]
      if (argc < 4) { strcpy(reply, USAGE_TYPE); return false; }
      int next = 4;
      const char* hop = NULL;
      if (argc > 4 && !isLimitToken(argv[4])) { hop = argv[4]; next = 5; }
      if (!parseTypeEntry(argv[2], argv[3], NULL, e)) { strcpy(reply, "ERR: bad payload type or route"); return false; }
      if (hop != NULL && !parseHop(hop, e)) { strcpy(reply, "ERR: bad hex"); return false; }
      if (!parseLimits(&argv[next], argc - next, e)) { strcpy(reply, USAGE_TYPE); return false; }
    } else if (argc >= 2 && isGrpKeyword(argv[1])) {
      // add grp <hop> <chan> [hN] [>N]
      if (argc < 4) { strcpy(reply, USAGE_GRP); return false; }
      if (!parseGroupEntry(argv[2], argv[3], e)) { strcpy(reply, "ERR: bad hex"); return false; }
      if (!parseLimits(&argv[4], argc - 4, e)) { strcpy(reply, USAGE_GRP); return false; }
    } else if (argc >= 2 && isAnonKeyword(argv[1])) {
      // add anon <hop> <src> <dst> [hN] [>N]
      if (argc < 5) { strcpy(reply, USAGE_ANON); return false; }
      if (!parseAnonEntry(argv[2], argv[3], argv[4], e)) { strcpy(reply, "ERR: bad hex"); return false; }
      if (!parseLimits(&argv[5], argc - 5, e)) { strcpy(reply, USAGE_ANON); return false; }
    } else if (argc >= 2 && isAdvertKeyword(argv[1])) {
      // add advert <prefix> [hN] [>N]
      if (argc < 3) { strcpy(reply, USAGE_ADVERT); return false; }
      if (!parseAdvertEntry(argv[2], e)) { strcpy(reply, "ERR: bad key prefix, use 2, 4 or 6 hex chars"); return false; }
      if (!parseLimits(&argv[3], argc - 3, e)) { strcpy(reply, USAGE_ADVERT); return false; }
    } else {
      // add <hop> <src> <dst> [hN] [>N]
      if (argc < 4) { strcpy(reply, USAGE_DM); return false; }
      if (!parseEntry(argv[1], argv[2], argv[3], e)) { strcpy(reply, "ERR: bad hex"); return false; }
      if (!parseLimits(&argv[4], argc - 4, e)) { strcpy(reply, USAGE_DM); return false; }
    }
    int r = add(e);
    if (r == ADD_ERR_INVALID) { strcpy(reply, "ERR: all-wildcard rule"); return false; }
    if (r == ADD_ERR_TOO_BROAD) { strcpy(reply, "ERR: too broad, add a hop or >N"); return false; }
    if (r == ADD_ERR_DUPLICATE) { strcpy(reply, "ERR: duplicate"); return false; }
    if (r == ADD_ERR_FULL) { strcpy(reply, "ERR: full"); return false; }
    sprintf(reply, "OK: %d%s", r, matchesDirectRoutes(e) ? " (warn: direct routes)" : "");
    return true;
  }
  if (strcmp(cmd, "del") == 0) {
    if (argc != 2) { strcpy(reply, "ERR: usage acl del <n>"); return false; }
    char* end;
    long n = strtol(argv[1], &end, 10);
    if (*end != 0 || n < 1 || n > _count || !remove((int)n)) { strcpy(reply, "ERR: no such entry"); return false; }
    strcpy(reply, "OK");
    return true;
  }
  if (strcmp(cmd, "list") == 0) {
    if (argc > 2) { strcpy(reply, "ERR: usage acl list [page]"); return false; }
    int pages = pageCount();
    long page = 1;
    if (argc == 2) {
      char* end;
      page = strtol(argv[1], &end, 10);
      if (*end != 0 || page < 1 || (page > pages && !(page == 1 && pages == 0))) {
        strcpy(reply, "ERR: no such page");
        return false;
      }
    }
    if (_count == 0) { strcpy(reply, "(empty)"); return false; }
    char* dp = reply;
    int start = pageStart((int)page);
    int end = pageEnd(start);
    for (int i = start; i < end; i++) {
      char ent[FORMAT_MAX];
      formatEntry(_entries[i], ent);
      dp += sprintf(dp, "%s%d:%s h=%lu", i > start ? "\n" : "", i + 1, ent, (unsigned long)_hits[i]);
    }
    if (pages > 1) sprintf(dp, "\n(page %ld/%d)", page, pages);
    return false;
  }
  if (argc != 1) { strcpy(reply, "ERR: unexpected args"); return false; }

  if (strcmp(cmd, "clear") == 0) {
    clear();
    strcpy(reply, "OK");
    return true;
  }
  if (strcmp(cmd, "on") == 0 || strcmp(cmd, "off") == 0) {
    setEnabled(cmd[1] == 'n');
    strcpy(reply, "OK");
    return true;
  }
  if (strcmp(cmd, "status") == 0) {
    sprintf(reply, "acl %s, %d/%d entries, %lu hits", _enabled ? "on" : "off", _count,
            FWD_ACL_MAX_ENTRIES, (unsigned long)getTotalHits());
    return false;
  }
  if (strcmp(cmd, "reset") == 0) {
    resetHits();
    strcpy(reply, "OK");
    return false;   // hit counters are RAM only
  }
  strcpy(reply, "ERR: unknown acl command");
  return false;
}
