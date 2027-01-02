#pragma once
// Replay buffer of sequenced PUSH frames, kept until the server acks them.
// Slots live in PSRAM when available. Seq numbers are contiguous from
// oldestSeq() to nextSeq()-1; when full, the oldest entry is dropped and
// reported through the gap counters so the server learns about the loss.

#include <stdint.h>
#include <stddef.h>
#include <helpers/BaseSerialInterface.h>   // MAX_FRAME_SIZE

class WsPushRing {
  struct Slot {
    uint16_t len;
    uint8_t data[MAX_FRAME_SIZE];
  };
  Slot* _slots = nullptr;
  uint32_t _cap = 0;
  uint32_t _oldest = 1;   // oldest held seq
  uint32_t _next = 1;     // seq the next push gets

  Slot& slot(uint32_t seq) { return _slots[(seq - 1) % _cap]; }

public:
  // Allocates `capacity` slots (PSRAM first). Returns false if no memory.
  bool begin(uint32_t capacity);
  uint32_t capacity() const { return _cap; }

  // Empties the ring; the next push gets `next_seq` (>= 1).
  void reset(uint32_t next_seq) { _oldest = _next = next_seq; }

  // Appends a frame and returns its seq. If an old entry had to be dropped,
  // *dropped is set to its seq (else 0).
  uint32_t push(const uint8_t* frame, size_t len, uint32_t* dropped);

  // Frees every entry with seq <= `seq`.
  void ackUpTo(uint32_t seq);

  // Looks up a held entry. Returns false if seq is not held.
  bool get(uint32_t seq, const uint8_t** frame, size_t* len);

  uint32_t oldestSeq() const { return _oldest; }
  uint32_t nextSeq() const { return _next; }
  uint32_t count() const { return _next - _oldest; }
};
