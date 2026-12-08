#include "WsPushRing.h"
#include <string.h>
#include <stdlib.h>
#ifdef ESP32
  #include <esp_heap_caps.h>
#endif

bool WsPushRing::begin(uint32_t capacity) {
  if (capacity == 0) return false;
  size_t bytes = sizeof(Slot) * (size_t)capacity;
#ifdef ESP32
  _slots = (Slot*) heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!_slots) _slots = (Slot*) malloc(bytes);
#else
  _slots = (Slot*) malloc(bytes);
#endif
  if (!_slots) return false;
  _cap = capacity;
  _oldest = _next = 1;
  return true;
}

uint32_t WsPushRing::push(const uint8_t* frame, size_t len, uint32_t* dropped) {
  if (dropped) *dropped = 0;
  if (len > MAX_FRAME_SIZE) len = MAX_FRAME_SIZE;
  if (count() >= _cap) {          // full: drop the oldest
    if (dropped) *dropped = _oldest;
    _oldest++;
  }
  uint32_t seq = _next++;
  Slot& s = slot(seq);
  s.len = (uint16_t)len;
  memcpy(s.data, frame, len);
  return seq;
}

void WsPushRing::ackUpTo(uint32_t seq) {
  if (seq >= _next) seq = _next - 1;
  if (seq >= _oldest) _oldest = seq + 1;
}

bool WsPushRing::get(uint32_t seq, const uint8_t** frame, size_t* len) {
  if (seq < _oldest || seq >= _next) return false;
  Slot& s = slot(seq);
  *frame = s.data;
  *len = s.len;
  return true;
}
