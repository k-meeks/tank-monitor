# Nee-Vo (Otodata) BLE Protocol — tank level decode

Saved: 2026-11-16. Reverse-engineered from a phone-app capture (`ble_output.txt`,
`ble_output_det.txt`) plus the Home Assistant community thread
https://community.home-assistant.io/t/bluetooth-propane-tank-monitor-esphome-otodata-nee-vo-ferrellgas-ble/430476
(confirmed working by multiple ESPHome users).

## Device identity
- Outwardly branded "Ferrellgas" / "Nee-Vo"; actually made by **Otodata**.
- Models: TM5030 / TM6030. Captured unit's primary-ad local name contains `OTTO3281`.
- Sealed, battery-powered (10–15 yr internal cell), cellular uplink to Otodata cloud + BLE broadcast
  for the Nee-Vo phone app and infield diagnostics.
- The BLE broadcast is **unencrypted** and readable by any BLE scanner — no activation code needed
  for BLE (the activation code is only for the Otodata cloud / Nee-Vo app account).

## Where the tank level lives
**In the BLE device name (Complete Local Name), in the scan response — not the primary advertisement.**

Format: `level: NN.N % horiz` or `level: NN.N % vert`

- `NN.N` = tank fill percentage, one decimal (e.g. `56.0`).
- `horiz` / `vert` = tank mounting orientation (horizontal / vertical tank).
- Decode: parse the float immediately after the literal `level: ` and up to the next space.

Because the `level: ...` name is in the **scan response**, the receiver MUST use **active scanning**
(scan requests solicited) — a passive scanner sees only the primary advertisement, whose Complete
Local Name is a diagnostic string `<serial>|<flag>|<rssi>` and does **not** contain the level.

## Primary advertisement (reference — does NOT contain the level)
From `ble_output.txt` (MAC `CD:4F:AC:08:CA:31`, level 56.0 % horiz):

```
02 01 06                                  Flags: LE General Discoverable + BR/EDR not supported
1A FF B1 03                               Mfr Specific Data, CID 0x03B1 (LE)
   4F 54 54 4F 33 32 38 31                ASCII "OTTO3281"
   96 94 6F 01 10 18 10 03 AE 04 02 1E    opaque (likely serial/status/counter)
   A6 13 00 04                            opaque
0F 09 33 31 31 34 38 30 2E 35 7C 30 7C   Complete Local Name "311480.5|0|..."
   2D 37 30                                ..."-70"  → "<serial>|<flag>|<rssi dBm>"
05 12 28 00 F0 00                        AD type 0x12 (proprietary), 4 bytes
03 19 43 05                              Appearance 0x0543
```

The `311480.5|0|-70` local name appears to be `<serial>.5 | <flag> | <rssi>`. Not used for decode.

## Scan response (where the level IS)
Active-scan solicits a scan-response packet from the Nee-Vo whose Complete Local Name is
`level: NN.N % <orient>`. Captured example (matches `ble_output_det.txt` header line
`level: 56.0 % horiz`):

```
Complete Local Name = "level: 56.0 % horiz"
```

This is what ESPHome's `on_ble_advertise` `x.get_name()` returns, and what the nice!nano's
`Bluefruit.Scanner.parseReportByType(..., BLE_GAP_AD_TYPE_COMPLETE_LOCAL_NAME, ...)` will see on the
scan-response report.

## GATT (not used by the active ESPHome firmware)
`ble_output_det.txt` discovered services after a GATT connect:

| Service | Chars | Notes |
|---|---|---|
| `0x1800` Generic Access | 2A00/2A01/2A04/2AA6 | standard |
| `0x1801` Generic Attribute | 2A05 (Indicate) | standard |
| `0x180a` Device Information | 2A29/2A24/2A25/2A27/2A26/2A28 | standard |
| `0xFE59` | `8ec90003-...` (Write, Indicate) | Nordic-ish custom |
| `7F311EA3-ca6a-455d-9522-2c9a43481b5d` | `7f310101-...` (Write, Indicate), **`7f310104-...` (Read)** | custom — `7f310104` Read is the most likely level-via-GATT source if passive name decode ever fails |
| `6E400001-b5a3-f393-e0a9-e50e24dcca9e` | `6e400002-...` (Write), `6e400003-...` (Notify) | Nordic UART service |

**The active ESPHome firmware does NOT use GATT** — the passive active-scan name decode works
reliably on ESP32 (confirmed by multiple users in the HA community thread, who used exactly this
sensor with `esp32_ble_tracker`). So no GATT connect/read fallback is implemented.

The archived nRF5284 firmware (`firmware/nrf52_archive/`) carried a GATT fallback (via
`BLEClientUart` on the Nordic UART service) as a contingency for the nRF5284's active scan not
soliciting a response — that contingency turned out unnecessary on ESP32. The GATT service map
above is preserved for reference: if the ESP32 scan path ever fails on a specific board, the
fallback would be an ESPHome `ble_client` read of `7f310104-...` (which requires confirming the
raw byte format — the `ble_output_det.txt` capture dropped with `STATUS_257` before any
characteristic value was read).

Caveats:
- The Nee-Vo appears to limit GATT session length (~20 s, `STATUS_257`) — a GATT fallback, if ever
  added, must be one-shot with a short watchdog, not a persistent connection.
- The Nee-Vo may require a command written to RXD (`6e400002`) to solicit a UART notify response;
  the archived firmware only listened.

## Match strategy for the bridge
1. Active scan, filter by MAC `CD:4F:AC:08:CA:31` (configurable in firmware).
2. On each report whose Complete Local Name starts with `level: `, parse the float → level %.
3. If `TANK_MAC` is left all-zero, match any device whose name starts with `level:` instead (useful
   for first-time discovery before you know the MAC).

## Open questions
- Does the Nee-Vo broadcast the scan response on a fixed cadence, or only for a window after a scan
  request? ESPHome users report reliable reception with default `esp32_ble_tracker` intervals, so the
  scan response appears to be sent routinely. `TODO-VERIFY` on the nice!nano.
