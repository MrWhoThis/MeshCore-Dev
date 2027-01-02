#pragma once
// Saves the replay ring across a deliberate restart (see WsGuard).
//
// The snapshot carries the boot id and the seq numbers, so after the restart
// the radio resumes the same numbering: the server still knows what it acked
// for that boot id, drops anything it already has and gets the rest. Seqs that
// did not fit are simply missing, so the server counts them as lost.
//
// A snapshot must be used at most once. Restoring the same one twice would
// reuse seqs the server has since acked for other frames, and it would drop
// the new frames as duplicates. The caller deletes it before using what it
// read, and starts a new boot id if it can't.
//
// Pure logic over two small stream interfaces, so it is unit-tested natively.
// Layout (little-endian): header, then [len u16][frame] per entry, then a
// CRC-32 of everything before it. A snapshot cut short by a power loss fails
// the length or CRC check and is ignored.

#include "WsPushRing.h"

class WsByteSink {
public:
  virtual bool write(const uint8_t* data, size_t len) = 0;   // all or false
};
class WsByteSource {
public:
  virtual bool read(uint8_t* dest, size_t len) = 0;          // all or false
};

struct WsRingSession {
  uint32_t bootId = 0;
  uint32_t gapFirst = 0, gapCount = 0;   // overflow not yet reported to the server
};

class WsRingStore {
public:
  // Bytes a snapshot of everything in the ring needs.
  static size_t sizeOf(WsPushRing& ring);

  // Writes the newest frames that fit in `maxBytes`. Returns false if nothing
  // could be saved or a write failed (the snapshot is then invalid).
  static bool save(WsPushRing& ring, const WsRingSession& session, size_t maxBytes, WsByteSink& out);

  // Reads a snapshot into an empty ring. On any error returns false and leaves
  // the ring empty at seq 1.
  static bool load(WsPushRing& ring, WsRingSession* session, WsByteSource& in);
};
