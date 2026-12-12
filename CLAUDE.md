# Tank Monitor

## What this project is
An ESP32-S3 device that scans the BLE advertisements broadcast by an **Otodata Nee-Vo** propane
tank monitor, decodes the tank level, and publishes it to Home Assistant over WiFi via ESPHome's
native API. BLE to the Nee-Vo (short range, near the tank) + WiFi to HA (through walls, long range)
in one device — the ESP32-S3 does both concurrently.

Personal project. No git actions requested from Claude (user manages git). No daily-log time tracking.

## Architecture (current - ESP32-S3 + ESPHome)
```
Nee-Vo tank monitor (Otodata, "OTTO3281")
   │  BLE advertisements + scan response, ~20-min cycle
   │  device name = "level: NN.N % horiz" (or "vert")
   ▼
ESP32-S3 (N16R8) running ESPHome
   │  esp32_ble_tracker (active scan, MAC filter, name parse)
   │  WiFi -> ESPHome native API to HA
   ▼
Home Assistant (ESPHome integration, auto-discovered)
   device: "NRF Tank Scanner"
   entities: Propane Level %, Nee-Vo RSSI dBm, Nee-Vo Heard (binary)
   hostname: nrf-tank-scanner.local (mDNS)
```

### Why this architecture (history)
The project started targeting a nice!nano (Teyleten nRF5284 clone, same board as `~/Code/Freezer_Monitor`)
as a pure BLE bridge: scan the Nee-Vo, re-advertise as BTHome v2, picked up by HA's native BTHome.
That firmware is in `firmware/nrf52_archive/` — the decode logic and BTHome design are sound, but the
nRF5284 has **no WiFi**, so the bridge had to be within BLE range of both the Nee-Vo (outdoors, near
the tank) and HA's Bluetooth (indoors) — impossible in this install. The ESP32-S3 (BLE + WiFi
concurrent) solves the two-link problem: it lives near the Nee-Vo, uplinks over WiFi. The user may
revisit the Nordic path later with a different nRF board; the archive is preserved for that.

## Nee-Vo BLE protocol (decode)
**CONFIRMED** (HA community ESPHome YAML, multiple users; matches `ble_output_det.txt` capture
2026-11-13 which shows `level: 56.0 % horiz (CD:4F:AC:08:CA:31)`):

- The Nee-Vo broadcasts on a **~20-min sleep cycle** (sealed 10-15 yr battery; the HA community
  thread reported `timestamp: 1309` s ≈ 21.8 min). The scanner runs continuously and catches each
  broadcast within one cycle — expect up to ~25 min for the first reading.
- The tank level is broadcast as the BLE **device name** (Complete Local Name), format
  `level: NN.N % horiz` or `level: NN.N % vert`.
- The `level: ...` name is in the **scan response**, NOT the primary advertisement. Active scanning
  is required — passive scanners see only the primary ad whose local name is a diagnostic
  `<serial>|0|<rssi>` string with no level.
- Decode = `parseFloat(name after "level: " up to next space)`.
- Full decode notes + GATT service map: `docs/neevo/ble-protocol.md`.

## ESPHome config
- `esphome/tank_monitor.yaml` — the active firmware config. Substitutions at the top for the Nee-Vo
  MAC and the stale threshold; everything else (WiFi, captive portal, native API, OTA, BLE tracker,
  sensors) is standard ESPHome.
- `esphome/secrets.yaml.example` — copy to `sephome/secrets.yaml` and fill in WiFi creds, API
  encryption key (`esphome keygen`), OTA + AP passwords. `secrets.yaml` is git-ignored.
- `esphome/README.md` — install + config + entity reference.

### Config knobs (in `tank_monitor.yaml`)
- `neevo_mac` (substitution) — target Nee-Vo MAC, on-air byte order (ESPHome normalizes). Default
  `CD:4F:AC:08:CA:31`. Set blank / drop the `mac_address:` filter to match any `level:`-prefixed name.
- `stale_minutes` (substitution) — no-scan window after which the "Nee-Vo Heard" binary sensor flips
  OFF. Default 30. Must be > the ~20-min broadcast cycle.
- `esphome.name` — `nrf-tank-scanner` → mDNS `nrf-tank-scanner.local`. ESPHome requires lowercase
  a-z / 0-9 / hyphens (no underscores), so the original "NRF_Tank_Scanner" intent is realized as
  `nrf-tank-scanner`; `friendly_name: "NRF Tank Scanner"` is the HA display name.
- `esp32.board` / `flash_size` — `esp32-s3-devkitc-1` / `16MB` for the N16R8. Adjust to your exact
  S3 board variant if the build complains. PSRAM (8MB) isn't enabled — this config doesn't need it.

## HA integration
ESPHome native API (the `api:` component). Once the device is on WiFi, HA auto-discovers it via the
ESPHome integration (install the integration if not already; it lists the device with no manual
config). Exposes:
- **Propane Level** (`sensor`, `%`, `state_class: measurement`) — decoded Nee-Vo level, updates
  ~every 20 min.
- **Nee-Vo RSSI** (`sensor`, `dBm`) — signal strength at the scanner, range diagnostic.
- **Nee-Vo Heard** (`binary_sensor`) — ON while the Nee-Vo is being heard within `stale_minutes`;
  use for HA alerts when the scanner loses the tank.

No MQTT broker, no BTHome, no HA Bluetooth adapter needed on the HA side — the uplink is WiFi.

## Code structure
```
esphome/                       ACTIVE firmware (ESP32-S3 + ESPHome)
  tank_monitor.yaml            the config (substitutions, wifi, ble_tracker, sensors)
  secrets.yaml.example         template - copy to secrets.yaml and fill in
  README.md                    install / config / entity reference
firmware/nrf52_archive/        ARCHIVED nRF5284 firmware (Arduino .ino + platformio.ini)
  tank_monitor/tank_monitor.ino   Bluefruit Central scan + BTHome v2 advertise + GATT fallback
  platformio.ini                  PlatformIO config for the nRF5284 build
docs/neevo/ble-protocol.md     Nee-Vo advertisement/scan-response decode + GATT service map
ble_output.txt                 original phone-app capture (primary advertisement only)
ble_output_det.txt             original phone-app capture (GATT scan + decoded level)
CLAUDE.md                      this file
README.md                      project overview
```

## Hardware
- **ESP32-S3 N16R8** (16 MB flash, 8 MB PSRAM) — BLE 5 (NimBLE) + WiFi, concurrent.
- **Antenna**: most ESP32-S3-WROOM-1 modules have a PCB antenna only; the `-1U` variant has U.FL.
  If the board lives physically near the Nee-Vo (outdoors in a weatherproof box, USB-powered), the
  PCB antenna is fine at short range and WiFi carries the uplink indoors — no external antenna
  needed. If the board must be indoors with an external antenna out a window, use a `-1U` (U.FL)
  variant or a board with an SMA jack.
- **Power**: USB wall power (outdoor outlet near the tank, or wherever placement allows). The
  captive-portal AP fallback covers first-time WiFi config without a USB cable.

## Known edge cases / TODO
- **Build/install**: not yet run through ESPHome on the actual S3 board. First `esphome run` will
  validate the `board` / `flash_size` for the N16R8; if the partition table is wrong for 16 MB,
  ESPHome usually fixes it automatically, but flag any compile error.
- **Decode on ESP32**: confirmed working by multiple ESP32 users in the HA community thread, so the
  primary scan-response name path is expected to just work. No GATT fallback implemented for ESPHome
  (unlike the archived nRF firmware) — if scan somehow doesn't solicit the response on this specific
  S3, the fallback would be an ESPHome `ble_client` read of `7f310104-...`, noted as a future TODO.
- **Range/placement**: the ESP32 must be within ~10 m line-of-sight of the Nee-Vo (BLE side); the
  WiFi side reaches HA through walls. If "Nee-Vo Heard" stays OFF after 30 min, move closer or check
  "Nee-Vo RSSI" — if RSSI never reports, the MAC filter is wrong or the Nee-Vo is out of range.

## Development process
Standard reminder: update this file after every bugfix or feature addition, capturing new edge
cases, changed logic/external behavior, and new options/flags. Keep entries terse — this file is a
reference, not documentation.

## This One Goes to Eleven
When presenting numbered lists of options to the user, the count must never be exactly 10. Fewer
than 10 is fine. More than 10 is fine. But if you arrive at exactly 10 options, add one more to make
11. Ten is never acceptable — these go to eleven.
