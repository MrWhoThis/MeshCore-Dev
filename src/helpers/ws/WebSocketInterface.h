#pragma once
// BaseSerialInterface that carries the companion protocol to the
// meshcore-api-proxy server over an outbound WebSocket (protocol v1, see
// WsProtocol.h). MyMesh is unchanged; this class:
//
//  * sends every push frame (code >= 0x80) as a sequenced PUSH kept in a PSRAM
//    replay ring until the server ACKs it, replaying after reconnects and
//    reporting overflow as GAP;
//  * sends replies to server commands as unsequenced RESP;
//  * implements PUSH_MESSAGES without touching MyMesh: when MyMesh signals
//    MSG_WAITING, the interface feeds it a local SYNC_NEXT_MESSAGE (only while
//    no server command is in flight) and turns each reply into a PUSH, so
//    queued messages move straight into the replay ring;
//  * always reports isConnected() so MyMesh keeps producing RX logs and
//    messages during an outage; they wait in the ring;
//  * runs WsGuard, which reconnects WiFi and restarts the radio when the link
//    stays down or a task stops (see WsGuard.h);
//  * saves the ring to flash before such a restart and resumes from it, with the
//    same boot id and seqs, so the server sees no loss and no repeats.

#include <helpers/BaseSerialInterface.h>
#include "WsProtocol.h"
#include "WsPushRing.h"
#include "WsLink.h"
#include "WsOta.h"
#include "WsSettings.h"
#include "WsGuard.h"
#include "WsRingStore.h"

#ifndef WS_RING_SLOTS
  #define WS_RING_SLOTS 8000      // ~1.5 MB of PSRAM at MAX_FRAME_SIZE
#endif
#ifndef WS_FW_VERSION
  #define WS_FW_VERSION "0.0.0"
#endif
#ifndef WS_BOARD
  #define WS_BOARD "unknown"
#endif

class WebSocketInterface : public BaseSerialInterface {
public:
  typedef void (*TimeCallback)(uint32_t unix_secs);

  // pubkey: the node's 32-byte identity key (reported in HELLO).
  // on_server_time: called with WELCOME's server time (to set the RTC).
  bool begin(const uint8_t* pubkey, TimeCallback on_server_time);

  WsSettings& settings() { return _settings; }
  bool isLive() const { return _live; }

  // BaseSerialInterface
  void enable() override { _enabled = true; }
  void disable() override { _enabled = false; }
  bool isEnabled() const override { return _enabled; }
  bool isConnected() const override { return _enabled; }
  bool isWriteBusy() const override;
  size_t writeFrame(const uint8_t src[], size_t len) override;
  size_t checkRecvFrame(uint8_t dest[]) override;
  void loop() override;

private:
  void handleInbound(const uint8_t* item, size_t len);
  void handleEnvelope(const uint8_t* env, size_t len);
  void sendHello();
  bool sendEnvelope(const uint8_t* env, size_t len);
  void pushSequenced(const uint8_t* frame, size_t len);
  void pump(int budget);
  void flushGap();
  void sendOtaStatuses();
  void saveRing();
  bool restoreRing();

  WsSettings _settings;
  WsLink _link;
  WsPushRing _ring;
  WsOta _ota;
  WsGuard _guard;
  TimeCallback _on_time = nullptr;
  uint8_t _pubkey[32];
  uint32_t _boot_id = 0;
  bool _enabled = false;
  bool _ready = false;

  // link / session state
  uint8_t _gen = 0;
  bool _link_up = false;
  bool _live = false;            // WELCOME received on this connection
  uint32_t _send_cursor = 1;     // next seq to transmit
  uint32_t _gap_first = 0, _gap_count = 0;
  unsigned long _last_rx_ms = 0, _last_ping_ms = 0;
  uint32_t _ping_nonce = 0;

  // command flow
  struct CmdSlot { uint16_t len; uint8_t data[MAX_FRAME_SIZE]; };
  static const int CMD_FIFO = 4;
  CmdSlot _cmds[CMD_FIFO];
  int _cmd_head = 0, _cmd_count = 0;
  bool _server_inflight = false;
  uint8_t _inflight_cmd = 0;     // its command code
  unsigned long _inflight_since = 0;
  bool _sync_wanted = false;     // MyMesh has queued messages to move into the ring
  bool _sync_injected = false;   // our local SYNC is being answered
};
