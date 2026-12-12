# ESPHome firmware - Tank Monitor (ESP32-S3)

This is the **active firmware** for the project. It runs on an ESP32-S3 (N16R8),
scans the Otodata Nee-Vo propane tank monitor's BLE advertisements, decodes the
tank level from the device name, and publishes it to Home Assistant over WiFi
via ESPHome's native API.

## Why this replaced the nRF5284 firmware

The nRF5284 build (`../firmware/nrf52_archive/`) was the right design for a
BLE-only board, but the nRF5284 has no WiFi — so the bridge had to be within
BLE range of *both* the Nee-Vo (outdoors, near the tank) and HA's Bluetooth
(indoors), which is impossible in this install. The ESP32-S3 does BLE + WiFi
concurrently: BLE to the Nee-Vo (short range, near the tank), WiFi to HA
(through walls, long range). One device, both links. The decode logic is
identical to the archived firmware.

## Install (via the Home Assistant ESPHome add-on)

The ESPHome add-on running inside HA manages this device end-to-end — no `pip install esphome` on a
workstation, no separate CLI. The compile, USB-first-flash, OTA updates, and live logs all happen
from the HA UI.

1. In HA: **Settings → Add-ons → ESPHome** (install the official ESPHome add-on if not already).
2. Open the ESPHome dashboard ("OPEN WEB UI").
3. **+ NEW DEVICE**, name it `nrf-tank-scanner` (the dashboard enforces lowercase-hyphens).
4. Choose **ESP32-S3** when prompted for the device type.
5. Click **EDIT** on the new device and **replace the entire starter YAML** with the contents of
   `tank_monitor.yaml` from this folder.
6. **Secrets**: dashboard three-dot menu → **Secrets**. Add `wifi_ssid`, `wifi_password`,
   `ap_password`, `api_key`, `ota_password`. For `api_key`, the dashboard auto-generated one when
   you adopted the device in step 3-4 — copy it from the starter YAML before you overwrote it, or
   use the dashboard's key generator.
7. **INSTALL → Plug into this computer running Home Assistant** (USB, browser-based flasher) for
   the first install. Subsequent installs offer OTA over WiFi.
8. First-time WiFi: if the configured SSID isn't found at boot, the device boots a captive-portal
   AP "NRF Tank Scanner Setup" — connect to it (password = `ap_password` from Secrets) and pick
   your real WiFi.

The HA ESPHome integration auto-discovers the device once it's on WiFi — install the **ESPHome**
integration under Settings → Devices & Services if you haven't; the device "NRF Tank Scanner"
appears with no manual config, entities populate automatically.

## Configuration

All runtime config is in `tank_monitor.yaml`:

| Setting | Default | Purpose |
|---|---|---|
| `neevo_mac` (substitution) | `CD:4F:AC:08:CA:31` | Target Nee-Vo MAC. Find with nRF Connect / BLE Scanner. |
| `stale_minutes` (substitution) | `30` | No-scan window after which the "Nee-Vo Heard" binary sensor flips OFF. Must be > the Nee-Vo's ~20-min broadcast cycle. |
| `esphome.name` | `nrf-tank-scanner` | mDNS hostname → `nrf-tank-scanner.local`. Rename for a different network-sweep name. |
| `esp32.board` | `esp32-s3-devkitc-1` | Swap for your specific S3 board variant if needed. |
| `esp32.flash_size` | `16MB` | Matches N16R8. Adjust if your board differs. |
| `logger.level` | `INFO` | Bump to `DEBUG` or `VERBOSE` to see raw BLE scan lines. |

## What it exposes to Home Assistant

Via the ESPHome native API (auto-discovered by HA once the device is on WiFi):

| Entity | Type | Notes |
|---|---|---|
| Propane Level | sensor `%` | The decoded Nee-Vo level (e.g. `56.0`). Updates on each Nee-Vo broadcast (~20 min). |
| Nee-Vo RSSI | sensor `dBm` | Signal strength at the scanner — range/placement diagnostic. |
| Nee-Vo Heard | binary_sensor | ON while the scanner is hearing the Nee-Vo within `stale_minutes`; flips OFF otherwise. Use for alerts. |

## Verifying it works

1. Flash, let it join WiFi (check the dashboard or `esphome logs tank_monitor.yaml`).
2. Place it within BLE range of the Nee-Vo (~10 m line-of-sight; less through tank metal/walls).
3. Within ~20-25 min (one Nee-Vo broadcast cycle), "Propane Level" should populate with a real value.
4. If "Nee-Vo Heard" stays OFF after 30 min, the scanner isn't receiving the Nee-Vo — move closer or check `Nee-Vo RSSI` (if it never reports, the MAC filter is wrong or the Nee-Vo is out of range).

## Decode reference

`docs/neevo/ble-protocol.md` — full Nee-Vo advertisement/scan-response decode notes. The ESPHome
lambda in `tank_monitor.yaml` implements the primary decode path (scan-response device name
`level: NN.N % horiz`). The GATT fallback that the archived nRF5284 firmware carried is **not**
implemented here — ESP32 active scanning reliably solicits the Nee-Vo's scan response (confirmed by
multiple ESP32 users in the HA community thread), so the fallback isn't needed on this platform.
