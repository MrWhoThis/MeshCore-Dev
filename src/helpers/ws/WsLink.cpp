#include "WsLink.h"
#include "WsProtocol.h"
#include "WsGuard.h"
#include <Arduino.h>
#include <WiFi.h>
#include <WebSocketsClient.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/ringbuf.h>
#include <esp_heap_caps.h>

#ifdef WS_DEBUG_LOGGING
  #define WS_LOG(fmt, ...) Serial.printf("[ws-link] " fmt "\n", ##__VA_ARGS__)
#else
  #define WS_LOG(...) do {} while (0)
#endif

#ifndef WS_LINK_OUT_BYTES
  #define WS_LINK_OUT_BYTES (32 * 1024)
#endif
#ifndef WS_LINK_IN_BYTES
  #define WS_LINK_IN_BYTES (8 * 1024)
#endif
#ifndef WS_RECONNECT_MS
  #define WS_RECONNECT_MS 5000
#endif

// The full Mozilla CA bundle compiled into the core's mbedtls (the format
// WiFiClientSecure::setCACertBundle expects), so wss:// through Cloudflare is
// verified without pinning a root that Cloudflare may rotate.
extern const uint8_t _binary_x509_crt_bundle_start[] asm("_binary_x509_crt_bundle_start");

static WebSocketsClient ws;

static RingbufHandle_t makeRingbuf(size_t bytes) {
  uint8_t* storage = (uint8_t*) heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  StaticRingbuffer_t* ctl = (StaticRingbuffer_t*) heap_caps_malloc(sizeof(StaticRingbuffer_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (storage && ctl) {
    RingbufHandle_t rb = xRingbufferCreateStatic(bytes, RINGBUF_TYPE_NOSPLIT, storage, ctl);
    if (rb) return rb;
  }
  if (storage) heap_caps_free(storage);
  if (ctl) heap_caps_free(ctl);
  return xRingbufferCreate(bytes, RINGBUF_TYPE_NOSPLIT);   // internal RAM fallback
}

bool WsLink::begin(const WsSettings* settings) {
  _settings = settings;
  _out = makeRingbuf(WS_LINK_OUT_BYTES);
  _in = makeRingbuf(WS_LINK_IN_BYTES);
  if (!_out || !_in) return false;
  _settings->buildHeaders(_headers, sizeof(_headers), false);
  // core 0 alongside the WiFi stack; the mesh loop runs on ARDUINO_RUNNING_CORE (1)
  return xTaskCreatePinnedToCore(taskEntry, "ws_link", 8192, this, 2, nullptr, 0) == pdPASS;
}

bool WsLink::send(uint8_t gen, const uint8_t* env, size_t len) {
  if (!_out || len == 0 || len > WS_MAX_ENVELOPE) return false;
  uint8_t buf[WS_MAX_ENVELOPE + 1];
  buf[0] = gen;
  memcpy(buf + 1, env, len);
  return xRingbufferSend((RingbufHandle_t)_out, buf, len + 1, 0) == pdTRUE;
}

size_t WsLink::outboundFree() const {
  return _out ? xRingbufferGetCurFreeSize((RingbufHandle_t)_out) : 0;
}

size_t WsLink::receive(uint8_t* dest, size_t cap) {
  if (!_in) return 0;
  size_t size = 0;
  void* item = xRingbufferReceive((RingbufHandle_t)_in, &size, 0);
  if (!item) return 0;
  size_t n = 0;
  if (size <= cap) { memcpy(dest, item, size); n = size; }
  vRingbufferReturnItem((RingbufHandle_t)_in, item);
  return n;
}

void WsLink::postInbound(const uint8_t* data, size_t len) {
  if (xRingbufferSend((RingbufHandle_t)_in, data, len, 0) != pdTRUE) {
    WS_LOG("inbound buffer full, dropping %u bytes", (unsigned)len);
  }
}

void WsLink::postEvent(uint8_t kind, int gen) {
  uint8_t ev[2] = { kind, (uint8_t)(gen < 0 ? 0 : gen) };
  postInbound(ev, gen < 0 ? 1 : 2);
}

void WsLink::taskEntry(void* arg) {
  static_cast<WsLink*>(arg)->run();
}

void WsLink::onWsEvent(int type, uint8_t* payload, size_t length) {
  switch (type) {
    case WStype_CONNECTED:
      _gen++;
      _up = true;
      // anything still queued belongs to the previous connection
      for (;;) {
        size_t sz;
        void* it = xRingbufferReceive((RingbufHandle_t)_out, &sz, 0);
        if (!it) break;
        vRingbufferReturnItem((RingbufHandle_t)_out, it);
      }
      WS_LOG("connected (gen %u)", _gen);
      postEvent(LINK_EV_CONNECTED, _gen);
      break;
    case WStype_DISCONNECTED:
      if (_up) {
        _up = false;
        WS_LOG("disconnected");
        postEvent(LINK_EV_DISCONNECTED);
      }
      break;
    case WStype_BIN: {
      if (length == 0 || length > WS_MAX_ENVELOPE) break;
      uint8_t buf[WS_MAX_ENVELOPE + 1];
      buf[0] = LINK_EV_ENVELOPE;
      memcpy(buf + 1, payload, length);
      postInbound(buf, length + 1);
      break;
    }
    case WStype_ERROR:
      WS_LOG("error");
      break;
    default:   // text, fragments, ws-level ping/pong: not used by protocol v1
      break;
  }
}

void WsLink::run() {
  const WsSettings* s = _settings;
  bool started = false;

  for (;;) {
    WsGuard::beatLink();
    if (WiFi.status() != WL_CONNECTED) {
      if (_up) { _up = false; postEvent(LINK_EV_DISCONNECTED); }
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    if (!started) {
      WS_LOG("connecting to %s://%s:%u%s", s->secure ? "wss" : "ws", s->host, s->port, s->path);
      ws.onEvent([this](WStype_t type, uint8_t* payload, size_t length) { onWsEvent(type, payload, length); });
      ws.setExtraHeaders(_headers);
      ws.setReconnectInterval(WS_RECONNECT_MS);
      if (s->secure) {
        ws.beginSslWithBundle(s->host, s->port, s->path, _binary_x509_crt_bundle_start, "");
      } else {
        ws.begin(s->host, s->port, s->path, "");
      }
      started = true;
    }

    if (_reconnect_requested) {
      _reconnect_requested = false;
      WS_LOG("reconnect requested");
      ws.disconnect();   // the library reconnects after WS_RECONNECT_MS
    }

    ws.loop();

    // drain outbound for the current connection
    for (int i = 0; i < 16; i++) {
      size_t sz;
      uint8_t* it = (uint8_t*) xRingbufferReceive((RingbufHandle_t)_out, &sz, 0);
      if (!it) break;
      if (_up && sz > 1 && it[0] == _gen) ws.sendBIN(it + 1, sz - 1);
      vRingbufferReturnItem((RingbufHandle_t)_out, it);
    }

    vTaskDelay(1);
  }
}
