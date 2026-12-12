# Tank Monitor

An ESP32-S3 device that reads the tank level broadcast by an **Otodata Nee-Vo** propane tank
monitor over BLE and forwards it to Home Assistant over WiFi via ESPHome. No gateway, no MQTT
broker, no HA Bluetooth adapter required.

## How it works

1. An **ESP32-S3** (running ESPHome) performs an **active BLE scan**, filtered to the Nee-Vo's MAC.
2. The Nee-Vo broadcasts its tank level as its BLE **device name** in the scan response, format
   `level: 56.0 % horiz`, on a ~20-min cycle. The scanner parses that name → level %.
3. The ESP32 publishes the level to Home Assistant over **WiFi** via ESPHome's native API
   (auto-discovered by HA — no manual config).
4. HA exposes **Propane Level**, **Nee-Vo RSSI**, and a **Nee-Vo Heard** binary sensor for
   stale-data alerting.

```
Nee-Vo tank monitor  ──BLE ads + scan response (~20-min cycle)──▶  ESP32-S3 (ESPHome)
   device name = "level: NN.N % horiz"                                active scan + parse
                                                                          │
                                                                          ▼  WiFi
                                                              Home Assistant (ESPHome integration)
                                                              device: "NRF Tank Scanner"
                                                              hostname: nrf-tank-scanner.local
```

## Why ESP32-S3 (not the nRF5284)

This project started on a nice!nano (nRF5284) as a pure BLE bridge that re-advertised the level as
BTHome for HA's native Bluetooth to pick up. That firmware is preserved in `firmware/nrf52_archive/`
— the decode logic is sound, but the nRF5284 has **no WiFi**, so the bridge had to be within BLE
range of *both* the Nee-Vo (outdoors) and HA's BT (indoors), which is impossible in this install.
The ESP32-S3 does BLE + WiFi concurrently: BLE to the Nee-Vo near the tank, WiFi to HA through the
walls. One device, both links.

## Status

ESPHome config written, **not yet installed on the S3 board**. Open items: first `esphome run`
validates the `board`/`flash_size` for the N16R8; then confirm the scan-response name decode works
on the S3 (it's confirmed working on ESP32 by multiple HA community users, so expected to just work).

---

## Quick start

Via the ESPHome add-on running in Home Assistant (no workstation CLI):

1. **HA → Settings → Add-ons → ESPHome** → open the dashboard → **+ NEW DEVICE** → name it
   `nrf-tank-scanner` → choose **ESP32-S3**.
2. **EDIT** the new device and replace the starter YAML with the contents of `esphome/tank_monitor.yaml`.
3. **Secrets**: dashboard three-dot menu → **Secrets** — add `wifi_ssid`, `wifi_password`,
   `ap_password`, `api_key` (auto-generated when you adopted the device — copy from the starter
   YAML before overwriting), `ota_password`.
4. Set the Nee-Vo MAC in `tank_monitor.yaml` (`neevo_mac` substitution at the top). Default
   `CD:4F:AC:08:CA:31` — find yours with nRF Connect / BLE Scanner.
5. **INSTALL → Plug into this computer** (USB, browser flasher) for the first install. After that,
   OTA over WiFi.
6. **HA integration**: install the ESPHome integration (Settings → Devices & Services) if you
   haven't — the device auto-discovers as "NRF Tank Scanner", entities populate automatically.

Full install details + first-time-WiFi captive-portal notes: `esphome/README.md`.

---

## Hardware

| Part | Spec / notes |
|---|---|
| MCU | ESP32-S3 N16R8 (16 MB flash, 8 MB PSRAM) — BLE 5 + WiFi, concurrent |
| Antenna | PCB antenna is fine if the board lives near the Nee-Vo (outdoors, weatherproof box, USB-powered); use a `-1U` (U.FL) variant or an SMA-jack board only if you need the board indoors with an external antenna out a window |
| Power | USB wall power (outdoor outlet near the tank ideal) |
| Enclosure | weatherproof if mounted outdoors |

---

## Configuration

All runtime config is in `esphome/tank_monitor.yaml` (substitutions at the top):

| Setting | Default | Purpose |
|---|---|---|
| `neevo_mac` | `CD:4F:AC:08:CA:31` | Target Nee-Vo MAC (on-air byte order; ESPHome normalizes) |
| `stale_minutes` | `30` | No-scan window after which "Nee-Vo Heard" flips OFF. Must be > the ~20-min broadcast cycle |
| `esphome.name` | `nrf-tank-scanner` | mDNS hostname → `nrf-tank-scanner.local` |
| `esp32.board` | `esp32-s3-devkitc-1` | Swap for your exact S3 board variant if the build complains |
| `esp32.flash_size` | `16MB` | Matches N16R8 |
| `logger.level` | `INFO` | `DEBUG`/`VERBOSE` to see raw BLE scan lines |

WiFi credentials, API key, and OTA password are in `esphome/secrets.yaml` (git-ignored).

---

## Home Assistant entities

Auto-created via the ESPHome integration:

| Entity | Type | Notes |
|---|---|---|
| Propane Level | sensor `%` | Decoded Nee-Vo level. Updates ~every 20 min (the Nee-Vo's broadcast cycle) |
| Nee-Vo RSSI | sensor `dBm` | Signal strength at the scanner — range/placement diagnostic |
| Nee-Vo Heard | binary_sensor | ON while the scanner hears the Nee-Vo within `stale_minutes`; OFF otherwise. Use for HA alerts |

---

## Nee-Vo BLE protocol

Full decode notes: `docs/neevo/ble-protocol.md`. Summary:

- The Nee-Vo broadcasts on a **~20-min sleep cycle** (sealed 10-15-yr battery).
- The level is in the BLE **device name** in the **scan response**, format `level: NN.N % horiz`.
- Active scanning required — passive scanners see only the primary ad (`<serial>|0|<rssi>`, no level).
- The ESP32 does NOT connect to the Nee-Vo over GATT — passive name decode is enough, and confirmed
  working on ESP32 by multiple HA community users.

---

## Finding your Nee-Vo's MAC

1. Install **nRF Connect for Mobile** (free, Android/iOS) or any BLE scanner app.
2. Stand near the propane tank and scan.
3. Look for a device whose name (after tapping to trigger active scan) reads
   `level: NN.N % horiz` — that's the Nee-Vo.
4. Copy its MAC into `esphome/tank_monitor.yaml` → `neevo_mac` substitution.

---

## Repository layout

```
esphome/                       ACTIVE firmware (ESP32-S3 + ESPHome)
  tank_monitor.yaml            config: substitutions, wifi, ble_tracker, sensors
  secrets.yaml.example         template - copy to secrets.yaml and fill in
  README.md                    install / config / entity reference
firmware/nrf52_archive/        ARCHIVED nRF5284 firmware (Arduino + PlatformIO)
  tank_monitor/tank_monitor.ino   Bluefruit Central scan + BTHome v2 + GATT fallback
  platformio.ini                  PlatformIO config for the nRF5284 build
docs/neevo/ble-protocol.md     Nee-Vo advertisement/scan-response decode + GATT service map
ble_output.txt                 original phone-app capture (primary advertisement)
ble_output_det.txt             original phone-app capture (GATT scan + decoded level)
CLAUDE.md                      project memory / architecture / config / TODOs
README.md                      this file
```

## Verifying it works

1. Flash, let it join WiFi (`esphome logs esphome/tank_monitor.yaml` to watch).
2. Place it within BLE range of the Nee-Vo (~10 m line-of-sight; less through tank metal/walls).
3. Within ~20-25 min (one broadcast cycle), **Propane Level** should populate with a real value.
4. If **Nee-Vo Heard** stays OFF after 30 min, the scanner isn't receiving the Nee-Vo — move closer,
   or check **Nee-Vo RSSI** (if it never reports, the MAC filter is wrong or the Nee-Vo is out of range).
