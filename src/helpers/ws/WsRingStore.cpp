#include "WsRingStore.h"
#include "WsProtocol.h"
#include <string.h>

#define STORE_MAGIC    0x31525357u   // "WSR1"
#define HEADER_BYTES   24            // magic, boot id, first seq, next seq, gap first, gap count
#define TRAILER_BYTES  4

static uint32_t crcUpdate(uint32_t crc, const uint8_t* p, size_t n) {
  while (n--) {
    crc ^= *p++;
    for (int i = 0; i < 8; i++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1)));
  }
  return crc;
}

static size_t entryBytes(WsPushRing& ring, uint32_t seq) {
  const uint8_t* frame; size_t len;
  return ring.get(seq, &frame, &len) ? 2 + len : 0;
}

size_t WsRingStore::sizeOf(WsPushRing& ring) {
  size_t total = HEADER_BYTES + TRAILER_BYTES;
  for (uint32_t s = ring.oldestSeq(); s < ring.nextSeq(); s++) total += entryBytes(ring, s);
  return total;
}

bool WsRingStore::save(WsPushRing& ring, const WsRingSession& session, size_t maxBytes, WsByteSink& out) {
  if (session.bootId == 0) return false;
  uint32_t first = ring.oldestSeq();
  size_t total = sizeOf(ring);
  while (total > maxBytes && first < ring.nextSeq()) total -= entryBytes(ring, first++);
  if (first >= ring.nextSeq()) return false;

  uint8_t buf[HEADER_BYTES];
  ws_put_u32(buf, STORE_MAGIC);
  ws_put_u32(buf + 4, session.bootId);
  ws_put_u32(buf + 8, first);
  ws_put_u32(buf + 12, ring.nextSeq());
  ws_put_u32(buf + 16, session.gapFirst);
  ws_put_u32(buf + 20, session.gapCount);
  uint32_t crc = crcUpdate(0xFFFFFFFFu, buf, HEADER_BYTES);
  if (!out.write(buf, HEADER_BYTES)) return false;

  for (uint32_t s = first; s < ring.nextSeq(); s++) {
    const uint8_t* frame; size_t len;
    if (!ring.get(s, &frame, &len)) return false;
    uint8_t l[2] = { (uint8_t)(len & 0xFF), (uint8_t)(len >> 8) };
    crc = crcUpdate(crcUpdate(crc, l, 2), frame, len);
    if (!out.write(l, 2) || (len && !out.write(frame, len))) return false;
  }
  ws_put_u32(buf, ~crc);
  return out.write(buf, TRAILER_BYTES);
}

bool WsRingStore::load(WsPushRing& ring, WsRingSession* session, WsByteSource& in) {
  uint8_t h[HEADER_BYTES];
  ring.reset(1);
  if (!in.read(h, HEADER_BYTES) || ws_get_u32(h) != STORE_MAGIC) return false;
  WsRingSession got;
  got.bootId = ws_get_u32(h + 4);
  uint32_t first = ws_get_u32(h + 8), next = ws_get_u32(h + 12);
  got.gapFirst = ws_get_u32(h + 16);
  got.gapCount = ws_get_u32(h + 20);
  if (got.bootId == 0 || first == 0 || next <= first || next - first > ring.capacity()) return false;

  uint32_t crc = crcUpdate(0xFFFFFFFFu, h, HEADER_BYTES);
  ring.reset(first);
  bool ok = true;
  for (uint32_t s = first; ok && s < next; s++) {
    uint8_t l[2], frame[MAX_FRAME_SIZE];
    ok = in.read(l, 2);
    size_t len = ok ? (size_t)(l[0] | (l[1] << 8)) : 0;
    ok = ok && len <= MAX_FRAME_SIZE && (len == 0 || in.read(frame, len));
    if (!ok) break;
    crc = crcUpdate(crcUpdate(crc, l, 2), frame, len);
    ring.push(frame, len, nullptr);
  }
  uint8_t t[TRAILER_BYTES];
  if (!ok || !in.read(t, TRAILER_BYTES) || ws_get_u32(t) != ~crc) {
    ring.reset(1);
    return false;
  }
  *session = got;
  return true;
}
