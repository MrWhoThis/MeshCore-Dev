#pragma once
// Owns the WebSocket connection in its own FreeRTOS task, so TLS handshakes
// and reconnects never stall the mesh loop. The mesh task talks to it only
// through two byte ring buffers:
//
//   outbound  [gen u8][envelope...]   mesh -> link   (dropped if gen is stale)
//   inbound   [kind u8][...]          link -> mesh   (events and envelopes)
//
// Every successful connect bumps `gen`; the mesh task learns it from the
// LINK_EV_CONNECTED event and tags each send with it, so an envelope meant
// for an old connection can never leak onto a new one ahead of HELLO.

#include <stdint.h>
#include <stddef.h>
#include "WsSettings.h"

#define LINK_EV_CONNECTED     1   // [kind][gen u8]
#define LINK_EV_DISCONNECTED  2   // [kind]
#define LINK_EV_ENVELOPE      3   // [kind][envelope...]

class WsLink {
public:
  // Starts the task. `settings` must outlive the link.
  bool begin(const WsSettings* settings);

  // Queues an envelope for the connection identified by gen. Non-blocking;
  // false if the outbound buffer is full.
  bool send(uint8_t gen, const uint8_t* env, size_t len);

  // Free bytes in the outbound buffer (for back-pressure).
  size_t outboundFree() const;

  // Pops the next inbound item into dest (cap bytes). Returns its length, 0 if
  // none. Items longer than cap are dropped.
  size_t receive(uint8_t* dest, size_t cap);

  // Ask the task to drop the connection (it reconnects by itself).
  void requestReconnect() { _reconnect_requested = true; }

  bool isUp() const { return _up; }

private:
  static void taskEntry(void* arg);
  void run();
  void onWsEvent(int type, uint8_t* payload, size_t length);
  void postInbound(const uint8_t* data, size_t len);
  void postEvent(uint8_t kind, int gen = -1);

  const WsSettings* _settings = nullptr;
  void* _out = nullptr;   // RingbufHandle_t
  void* _in = nullptr;    // RingbufHandle_t
  volatile bool _up = false;
  volatile bool _reconnect_requested = false;
  uint8_t _gen = 0;
  char _headers[400];
};
