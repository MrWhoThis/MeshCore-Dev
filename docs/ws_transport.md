# WebSocket transport (remote companion radio)

Build `heltec_v4_companion_radio_ws` and the companion radio **dials out** to a
[meshcore-api-proxy](https://github.com/MrWhoThis/meshcore-api-proxy) server
over `wss://` (normally through a Cloudflare Tunnel) instead of listening on
TCP port 5000. The radio can then sit on any WiFi network.

The wire protocol, server side and rollout plan are specified in the proxy
repo: `docs/ws-firmware-redesign.md` (protocol v1). This file covers the
firmware side.

## What it does

- **Same companion protocol.** Frames are unchanged and wrapped in a small
  envelope (`src/helpers/ws/WsProtocol.h`). MyMesh is untouched apart from
  wider `#if` guards so the WiFi prefs/CLI exist in this build.
- **No silent loss.** Every push frame (raw RX log, adverts, path updates,
  messages...) gets a per-boot sequence number and stays in a PSRAM replay
  ring (`WS_RING_SLOTS`, default 8000 ≈ 1.5 MB) until the server acks it. On
  reconnect the server says what it already has and the radio replays the
  rest. If the ring overflows, the radio reports a GAP.
- **Messages are pushed.** When MyMesh queues a received message, the
  transport feeds it a local `SYNC_NEXT_MESSAGE` (only between server
  commands) and sends the reply as a sequenced push, so the device's small
  offline queue drains straight into the replay ring.
- **Always "connected" to MyMesh.** RX logging and message delivery continue
  during an outage; the frames wait in the ring.
- **Server clock.** WELCOME carries the server's time; the RTC is set from it.
- **Signed OTA with rollback** (below).

## Files

| File | Role |
|---|---|
| `src/helpers/ws/WebSocketInterface.*` | `BaseSerialInterface`: HELLO/WELCOME, ack/replay, GAP, ping, message push, CMD/RESP |
| `src/helpers/ws/WsLink.*` | FreeRTOS task (core 0) owning the WebSocket (links2004/WebSockets over `WiFiClientSecure` with the core's full CA bundle); talks to the mesh loop through ring buffers tagged with a connection generation |
| `src/helpers/ws/WsPushRing.*` | PSRAM replay ring |
| `src/helpers/ws/WsOta.*` | OTA task: HTTPS download with Range resume, SHA-256 + ed25519 check, boot-partition switch, confirm/rollback |
| `src/helpers/ws/WsStatus.*` | wording of the OLED status screen |
| `src/helpers/ws/WsSettings.*` | server URL, token, Cloudflare Access headers (NVS, build-flag defaults) |
| `bin/ws-sign-firmware.mjs` | key generation and image signing |
| `test/test_ws_transport/` | native unit tests (`pio test -e native -f test_ws_transport`) |

## Configure and build

Set these in `variants/heltec_v4/platformio.ini` (or a local env that extends
`heltec_v4_companion_radio_ws`):

| Flag | Meaning |
|---|---|
| `WIFI_SSID`, `WIFI_PWD` | WiFi defaults (the companion CLI's `set wifi.ssid` / `set wifi.pwd` override them) |
| `WS_SERVER_URL` | e.g. `wss://radio.example.com/radio` (`ws://host:5003/radio` for LAN bench tests) |
| `WS_DEVICE_TOKEN` | must equal the proxy's `WS_DEVICE_TOKEN` |
| `WS_CF_ACCESS_ID`, `WS_CF_ACCESS_SECRET` | Cloudflare Access service token, if the hostname is protected |
| `WS_OTA_PUBKEY` | ed25519 public key (64 hex). **Without it every OTA offer is rejected.** |
| `WS_FW_VERSION` | version reported in HELLO and used for rollback detection — bump it for every OTA image |

```bash
pio run -e heltec_v4_companion_radio_ws
pio run -e heltec_v4_companion_radio_ws -t upload     # first flash over USB
```

### Configure over USB serial

The WS build has no USB app interface, so the config CLI is always served on
USB serial (115200 baud, no button press needed). Values are saved to flash
and override the build flags; reboot to apply.

```
set wifi.ssid <name>            # spaces allowed, no quotes
set wifi.pwd <password>
set ws.url ws://192.168.1.10:5003/radio
set ws.token <proxy WS_DEVICE_TOKEN>
get ws.url                      # get ws.token only shows whether it is set and its length
reboot
```

Then `get wifi.status` should say `connected`, and the proxy logs the HELLO.

## OTA

1. Once: `node bin/ws-sign-firmware.mjs keygen ~/meshcore-ota-keys` — keep the
   private key offline. Put the printed public key in `WS_OTA_PUBKEY` (firmware)
   and `FIRMWARE_PUBKEY` (proxy `.env`).
2. Per release: bump `WS_FW_VERSION`, build, then
   `node bin/ws-sign-firmware.mjs sign ~/meshcore-ota-keys/ota-signing-key.pem .pio/build/heltec_v4_companion_radio_ws/firmware.bin 0.2.0 heltec_v4 <proxy FIRMWARE_DIR>`
3. On the server: `node tools/radio.js ota-push 0.2.0`.

The radio downloads the image into the inactive slot (the default 16 MB table
has two 6.25 MB app slots; the image is ~1.3 MB), checks size, SHA-256 and the
signature **before** switching the boot partition, and reboots. The new image
boots in *pending verify* (the core's bootloader has
`CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE`). It marks itself valid only after the
server answers its HELLO with WELCOME. A crash, a watchdog reset, or no
WELCOME within 5 minutes (`WS_OTA_CONFIRM_MS`) boots the previous image, and
its next HELLO reports `rolled_back`.

### Staying reachable (`WsGuard`)

Nobody is there to press reset, so the radio looks after its own link.
A small task on core 0 (`src/helpers/ws/WsGuard.*`, decisions in
`WsHealth.*`, unit-tested natively) checks once a second:

| Condition | Action | Define (default) |
|---|---|---|
| WiFi down | `WiFi.reconnect()`, again every interval; every third time stop and start the WiFi stack instead | `WS_GUARD_KICK_MS` (2 min) |
| Nothing from the server, WiFi up | stop and start the WiFi stack, again every interval | `WS_GUARD_SERVER_WIFI_MS` (12 min, 0 = off) |
| WiFi down | restart | `WS_GUARD_WIFI_REBOOT_MS` (10 min) |
| Nothing from the server (WiFi up or not) | restart | `WS_GUARD_SERVER_REBOOT_MS` (30 min, 0 = off) |
| Main loop or link task stopped | restart | `WS_GUARD_STALL_MS` (2 min) |

Nothing link-related restarts during an OTA download. The guard task is on the
ESP-IDF task watchdog, so a wedged core 0 panics and restarts instead.

**What a guard restart keeps.** The replay ring is in PSRAM, which a restart
clears, so the main loop first saves it to SPIFFS (`/ws_ring`, CRC-checked,
`WsRingStore.*`) with the boot id and seq numbers. The next boot deletes the
file and resumes the same session: the server still knows what it acked, so
nothing is repeated or lost, apart from packets heard during the restart
itself. If flash is short, the oldest frames are left out and the server counts
them as a seq jump. Still lost: anything waiting when the power goes, the radio
panics, the main loop itself is stuck, or someone restarts it by hand.

**Backing off.** The wait before a WiFi or server restart doubles after each
restart that did not bring the server back, up to `WS_GUARD_MAX_REBOOT_MS`
(4 h), so a long outage costs few restarts and little flash wear. Hearing from
the server resets it.

Because the boot id survives a guard restart, the proxy does not log `radio
rebooted` for one; its `radio.js status` still shows the new `resetReason`.

Before restarting, the guard records why in RTC memory. Every HELLO carries a
trailing `reset_reason` byte (power on, panic, task watchdog, brownout, ...,
or the guard's own reason), and the proxy logs it on `radio rebooted`.

### Status display

With an OLED fitted, a WebSocket build shows one screen in place of the usual
companion pages (`src/helpers/ui/companion-new/WsStatusScreen.h`, wording in
`WsStatus.*`, unit-tested natively). It turns off after `ui.auto_off_delay`
(10 minutes); any press lights it again. To slow OLED burn-in it dims after one
minute without a press and moves the picture by a few pixels every minute.
A saved delay of 15 s, the old default, is changed to 10 minutes at boot, so
use another value, such as 16, for a short delay.

| Line | Meaning |
|---|---|
| `LIVE` / `REPLAY n%` / `STARTING` / `NO PROXY` / `NO WIFI` | state of the link, and for how long |
| `Waiting` / `Lost` | frames the server has not acked / frames dropped because the ring was full, or held at a guard restart and not restored afterwards |
| `Heard` | LoRa packets per hour, and the age of the last one |
| `Restarts in` or `Up` / `Rst` | time until the guard (or an OTA rollback) restarts the radio, otherwise uptime and the last reset reason |

`Lost` carries over guard restarts and starts again at 0 after any other reset
(unless that reset interrupts the restore of a saved ring). Frames saved and
resumed are not lost.
It cannot include frames lost to a power cut or a crash. If a setting is
missing, the screen says `SETUP` and the command to type. Received messages are
not shown.

### Bench-test before the radio goes remote

Good image → confirmed; image that crashes at boot → rolled back; image with
the wrong `WS_SERVER_URL` → rolled back after 5 min; power cut and WiFi drop
mid-download; wrong signature; truncated file; downgrade.

## Not done yet

- Captive-portal provisioning of server URL / token (today: build flags or the
  serial CLI above).
- Recovery button at boot to open the portal.
- Stage 2 capabilities: `RX_META`, `SEND_AS`, device health push.
- V3 target (no PSRAM: smaller ring in internal RAM).
