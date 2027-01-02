#include "WsOta.h"
#include "WsProtocol.h"
#include <Arduino.h>
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <esp_ota_ops.h>
#include <esp_http_client.h>
// IDF's bundle attach (from the core's mbedtls, with the full CA bundle
// linked in). <esp_crt_bundle.h> resolves to Arduino's renamed copy, so
// declare it here.
extern "C" esp_err_t esp_crt_bundle_attach(void* conf);
#include <mbedtls/sha256.h>
#include <Ed25519.h>   // rweather Crypto; MeshCore avoids lib/ed25519's ed25519_verify (memory corruption bug)

#ifdef WS_DEBUG_LOGGING
  #define OTA_LOG(fmt, ...) Serial.printf("[ws-ota] " fmt "\n", ##__VA_ARGS__)
#else
  #define OTA_LOG(...) do {} while (0)
#endif

#ifndef WS_FW_VERSION
  #define WS_FW_VERSION "0.0.0"
#endif

#define OTA_CHUNK         4096
#define OTA_MAX_ATTEMPTS  6

static bool parseHex32(const char* hex, uint8_t out[32]) {
  if (!hex || strlen(hex) != 64) return false;
  for (int i = 0; i < 32; i++) {
    char b[3] = { hex[2 * i], hex[2 * i + 1], 0 };
    char* end;
    long v = strtol(b, &end, 16);
    if (*end) return false;
    out[i] = (uint8_t)v;
  }
  return true;
}

void WsOta::begin(const WsSettings* settings) {
  _settings = settings;
  _boot_ms = millis();
  _status_q = xQueueCreate(8, sizeof(WsOtaStatus));

  const esp_partition_t* running = esp_ota_get_running_partition();
  esp_ota_img_states_t st;
  if (running && esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
    _pending_verify = true;
    OTA_LOG("running a new image (%s), pending verification", WS_FW_VERSION);
    return;
  }

  // Not pending: if we were expecting a different version, the bootloader
  // rolled back to this one.
  Preferences prefs;
  if (prefs.begin("wsota", false)) {
    if (prefs.isKey("pend")) {
      char pend[32];
      prefs.getString("pend", pend, sizeof(pend));
      if (strcmp(pend, WS_FW_VERSION) != 0) {
        _hello_result = WS_OTA_ROLLED_BACK;
        OTA_LOG("update to %s was rolled back; running %s", pend, WS_FW_VERSION);
      }
      prefs.remove("pend");
    }
    prefs.end();
  }
}

void WsOta::onWelcome() {
  if (!_pending_verify) return;
  _pending_verify = false;
  esp_ota_mark_app_valid_cancel_rollback();
  Preferences prefs;
  if (prefs.begin("wsota", false)) { prefs.remove("pend"); prefs.end(); }
  OTA_LOG("image %s confirmed", WS_FW_VERSION);
  report(WS_OTA_CONFIRMED, 100, WS_FW_VERSION);
}

void WsOta::loop() {
  if (_pending_verify && millis() - _boot_ms > WS_OTA_CONFIRM_MS) {
    OTA_LOG("no WELCOME within %lu ms of booting a new image: rolling back", (unsigned long)WS_OTA_CONFIRM_MS);
    esp_ota_mark_app_invalid_rollback_and_reboot();
  }
}

uint32_t WsOta::msUntilRollback() const {
  if (!_pending_verify) return UINT32_MAX;
  unsigned long gone = millis() - _boot_ms;
  return gone >= WS_OTA_CONFIRM_MS ? 0 : WS_OTA_CONFIRM_MS - gone;
}

void WsOta::start(const WsOtaOffer& offer) {
  if (_busy) { OTA_LOG("offer %s ignored: update already running", offer.version); return; }
  _offer = offer;
  _busy = true;
  if (xTaskCreatePinnedToCore(taskEntry, "ws_ota", 8192, this, 1, nullptr, 0) != pdPASS) {
    _busy = false;
    report(WS_OTA_FAILED, 0, "no memory for task");
  }
}

bool WsOta::pollStatus(WsOtaStatus* out) {
  return _status_q && xQueueReceive((QueueHandle_t)_status_q, out, 0) == pdTRUE;
}

void WsOta::report(uint8_t state, uint8_t progress, const char* detail) {
  WsOtaStatus s;
  s.state = state;
  s.progress = progress;
  strncpy(s.detail, detail ? detail : "", sizeof(s.detail) - 1);
  s.detail[sizeof(s.detail) - 1] = 0;
  if (_status_q) xQueueSend((QueueHandle_t)_status_q, &s, 0);
}

void WsOta::taskEntry(void* arg) {
  WsOta* self = static_cast<WsOta*>(arg);
  self->run();
  self->_busy = false;
  vTaskDelete(nullptr);
}

// Downloads bytes [from, total) and writes them; updates *written. Returns
// false on any network/HTTP error (the caller retries from *written).
bool WsOta::fetchRange(uint32_t from, uint32_t total, void* ota_handle, void* sha_ctx, uint32_t* written) {
  const WsSettings* s = _settings;
  char url[300];
  snprintf(url, sizeof(url), "%s://%s:%u%s", s->secure ? "https" : "http", s->host, s->port, _offer.url);

  esp_http_client_config_t cfg = {};
  cfg.url = url;
  cfg.timeout_ms = 15000;
  cfg.buffer_size = 2048;
  if (s->secure) cfg.crt_bundle_attach = esp_crt_bundle_attach;
  esp_http_client_handle_t http = esp_http_client_init(&cfg);
  if (!http) return false;

  char auth[128];
  snprintf(auth, sizeof(auth), "Bearer %s", s->token);
  esp_http_client_set_header(http, "Authorization", auth);
  if (s->cf_id[0]) {
    esp_http_client_set_header(http, "CF-Access-Client-Id", s->cf_id);
    esp_http_client_set_header(http, "CF-Access-Client-Secret", s->cf_secret);
  }
  char range[40];
  if (from > 0) {
    snprintf(range, sizeof(range), "bytes=%u-", (unsigned)from);
    esp_http_client_set_header(http, "Range", range);
  }

  bool ok = false;
  uint8_t* buf = (uint8_t*) malloc(OTA_CHUNK);
  if (buf && esp_http_client_open(http, 0) == ESP_OK) {
    esp_http_client_fetch_headers(http);
    int status = esp_http_client_get_status_code(http);
    if ((from == 0 && status == 200) || (from > 0 && status == 206)) {
      uint8_t last_pct = (uint8_t)((uint64_t)from * 100 / total);
      ok = true;
      while (*written < total) {
        int n = esp_http_client_read(http, (char*)buf, OTA_CHUNK);
        if (n <= 0) { ok = (*written == total); break; }
        if (*written + (uint32_t)n > total) { OTA_LOG("server sent more than %u bytes", (unsigned)total); ok = false; break; }
        if (esp_ota_write((esp_ota_handle_t)(uintptr_t)ota_handle, buf, n) != ESP_OK) { ok = false; break; }
        mbedtls_sha256_update_ret((mbedtls_sha256_context*)sha_ctx, buf, n);
        *written += n;
        uint8_t pct = (uint8_t)((uint64_t)*written * 100 / total);
        if (pct >= last_pct + 5 || pct == 100) { last_pct = pct; report(WS_OTA_DOWNLOADING, pct); }
      }
    } else {
      OTA_LOG("HTTP %d for %s (from %u)", status, _offer.url, (unsigned)from);
    }
  }
  free(buf);
  esp_http_client_close(http);
  esp_http_client_cleanup(http);
  return ok;
}

void WsOta::run() {
  WsOtaOffer& o = _offer;
  OTA_LOG("offer %s, %u bytes, %s", o.version, (unsigned)o.size, o.url);
  report(WS_OTA_DOWNLOADING, 0, o.version);

  uint8_t pubkey[32];
  if (!parseHex32(WS_OTA_PUBKEY, pubkey)) { report(WS_OTA_REJECTED, 0, "no WS_OTA_PUBKEY in this build"); return; }
  if (o.url[0] != '/') { report(WS_OTA_REJECTED, 0, "url must be a path on the server"); return; }

  const esp_partition_t* target = esp_ota_get_next_update_partition(nullptr);
  if (!target) { report(WS_OTA_FAILED, 0, "no OTA partition"); return; }
  if (o.size == 0 || o.size > target->size) { report(WS_OTA_REJECTED, 0, "image size does not fit"); return; }

  esp_ota_handle_t h = 0;
  if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &h) != ESP_OK) { report(WS_OTA_FAILED, 0, "esp_ota_begin failed"); return; }

  mbedtls_sha256_context sha;
  mbedtls_sha256_init(&sha);
  mbedtls_sha256_starts_ret(&sha, 0);

  uint32_t written = 0;
  for (int attempt = 0; attempt < OTA_MAX_ATTEMPTS && written < o.size; attempt++) {
    if (attempt) {
      OTA_LOG("download interrupted at %u/%u, retrying", (unsigned)written, (unsigned)o.size);
      vTaskDelay(pdMS_TO_TICKS(2000 * attempt));
    }
    fetchRange(written, o.size, (void*)(uintptr_t)h, &sha, &written);
  }
  if (written != o.size) {
    esp_ota_abort(h);
    mbedtls_sha256_free(&sha);
    report(WS_OTA_FAILED, 0, "download failed");
    return;
  }

  report(WS_OTA_VERIFYING, 100);
  uint8_t digest[32];
  mbedtls_sha256_finish_ret(&sha, digest);
  mbedtls_sha256_free(&sha);

  if (memcmp(digest, o.sha256, 32) != 0) { esp_ota_abort(h); report(WS_OTA_REJECTED, 0, "sha256 mismatch"); return; }
  if (!Ed25519::verify(o.signature, pubkey, digest, 32)) { esp_ota_abort(h); report(WS_OTA_REJECTED, 0, "bad signature"); return; }
  if (esp_ota_end(h) != ESP_OK) { report(WS_OTA_REJECTED, 0, "invalid image"); return; }
  if (esp_ota_set_boot_partition(target) != ESP_OK) { report(WS_OTA_FAILED, 0, "set boot partition failed"); return; }

  Preferences prefs;
  if (prefs.begin("wsota", false)) { prefs.putString("pend", o.version); prefs.end(); }

  OTA_LOG("verified %s, rebooting", o.version);
  report(WS_OTA_REBOOTING, 100, o.version);
  vTaskDelay(pdMS_TO_TICKS(2000));   // let the status reach the server
  esp_restart();
}
