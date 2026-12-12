/*
 * Tank Monitor - nRF52840 BLE Central scanner + BTHome v2 Peripheral advertiser
 *
 * Reads the tank-level reading broadcast by an Otodata Nee-Vo propane tank monitor
 * and re-advertises it as a BTHome v2 packet that Home Assistant picks up natively.
 *
 * Board: Teyleten Pro Micro nRF52840 (nice!nano v2 clone)
 *   - Same board as ~/Code/Freezer_Monitor. In PlatformIO built as
 *     adafruit_feather_nrf52840 (same nRF52840 / SoftDevice S140 layout; the
 *     nice_nano board ID isn't shipped by the nordicnrf52 platform).
 *   - Board hardware notes: ~/Code/Freezer_Monitor/docs/hardware/teyleten-nrf52840-promicro.md
 *   - USB wall power (B+/B- left unconnected; no LS14250 safety constraints here).
 *
 * Decode path (primary): active scan -> Nee-Vo's scan-response device name is
 * "level: NN.N % horiz" -> parse float. See docs/neevo/ble-protocol.md.
 *
 * Decode path (fallback): if no scan-response name arrives within
 * GATT_FALLBACK_TRIGGER_MS, open a one-shot GATT connection to the Nee-Vo and
 * subscribe to its Nordic UART service (6e400001-...) TX notify characteristic
 * (6e400003-...) via Adafruit's BLEClientUart. Any bytes received in a short
 * window are logged (hex + ASCII) and heuristic-decoded.
 *
 *   NOTE: Adafruit's Bluefruit52Lib (core 1.7.0) ships no generic BLEClient /
 *   custom-characteristic read - only service-specific clients. So the custom
 *   7f310104 Read characteristic is NOT read here (would need raw
 *   sd_ble_gattc_read() SoftDevice calls - left as a future TODO, see
 *   docs/neevo/ble-protocol.md). The UART notify path is the Adafruit-supported
 *   fallback; it may or may not carry the level string - log will tell.
 *
 * BTHome v2 reference: ~/Code/Freezer_Monitor/docs/bthome/format-v2.md
 *   - UUID 0xFCD2, device info 0x40 (unencrypted, regular interval, v2)
 *   - Object IDs ascending: packet id 0x00 < tank level 0x03
 *   - 0x03 is BTHome "humidity" (uint16, factor 0.01, %) - chosen for the 0.01%
 *     resolution to preserve the Nee-Vo's one-decimal reading (56.0 -> 5600).
 *     BTHome has no native "tank level %" type; HA will create a humidity entity -
 *     rename it to "Propane Level" in HA. Change BTHOME_ID_TANK_LEVEL to switch.
 *
 * Multi-role: Bluefruit runs as Central (scanner OR one GATT connection) AND
 * Peripheral (BTHome advertiser). The central slot is shared: scanning is stopped
 * for the duration of a GATT cycle and restarted after disconnect.
 *
 * Built against: framework-arduinoadafruitnrf52 @ 1.7.0 (Adafruit nRF52 core),
 * pulled by PlatformIO nordicnrf52@10.12.0. API calls below confirmed against
 * that version; earlier TODO-VERIFY flags that are now resolved are un-flagged.
 */

#include <bluefruit.h>

// ===========================================================================
// Configuration
// ===========================================================================

// Target Nee-Vo MAC. Default: CD:4F:AC:08:CA:31 (from ble_output_det.txt).
// The SoftDevice stores BLE addresses little-endian, so the on-air bytes
// CD 4F AC 08 CA 31 are stored here reversed.
uint8_t const TANK_MAC[6] = { 0x31, 0xCA, 0x08, 0xAC, 0x4F, 0xCD };
// To match by name prefix instead (first-time discovery before you know the MAC),
// set TANK_MAC to all zeros and the matcher falls back to "level:" prefix.

#define BLE_DEVICE_NAME    "NRF_Tank_Scanner"

// Active scan duty, in 0.625 ms units (Bluefruit convention).
// 160/80 = 100 ms interval / 50 ms window -> ~50% scan duty. Aggressive but
// fine on USB wall power; ensures we catch the Nee-Vo's scan-response name.
#define SCAN_INTERVAL      160
#define SCAN_WINDOW        80

#define ADVERTISE_INTERVAL_MS  30000UL   // BTHome ad rebuild cadence (HA update rate)
#define STALE_TIMEOUT_MS       600000UL  // log "stale" if no scan in this window

#define BLE_TX_POWER           8         // +8 dBm, nRF52840 max

// --- GATT fallback ---------------------------------------------------------
// Enable the one-shot GATT connect + UART-notify-listen fallback when active-
// scan name decode goes stale. Compile-time so you can strip it entirely once
// passive decode is confirmed working on your hardware.
#define ENABLE_GATT_FALLBACK        1

// Trigger a GATT cycle when no scan-response name has arrived in this window.
// IMPORTANT: the Nee-Vo broadcasts on a ~20-min cycle (sealed 10-15 yr battery
// sleep schedule - HA community thread reported timestamp ~1309 s). This MUST
// be longer than the broadcast interval, otherwise the bridge considers scan
// "stale" during normal inter-broadcast gaps and fires GATT every retry window
// for nothing. 45 min = ~2.25x the interval - only fire if we've genuinely
// missed ~2 consecutive broadcasts.
#define GATT_FALLBACK_TRIGGER_MS    2700000UL   // 45 min

// Minimum spacing between GATT attempts, once triggered (scan is broken). The
// Nee-Vo drops GATT sessions after ~20 s - don't pummel it, but retry often
// enough to recover when the Nee-Vo comes back in range.
#define GATT_RETRY_INTERVAL_MS      600000UL    // 10 min

// Hard timeout for a whole GATT cycle (connect + discover + listen window).
#define GATT_TOTAL_TIMEOUT_MS       15000UL

// How long to wait for UART notify data after enabling TXD, before disconnecting.
#define GATT_LISTEN_WAIT_MS         3000UL

// ===========================================================================
// BTHome v2 constants (see docs/bthome/format-v2.md)
// Object IDs must stay in ascending order in the payload.
// ===========================================================================
#define BTHOME_UUID16_LO       0xD2   // 0xFCD2, little-endian
#define BTHOME_UUID16_HI       0xFC
#define BTHOME_DEVICE_INFO     0x40   // unencrypted, regular interval, version 2

#define BTHOME_ID_PACKET_ID    0x00   // uint8,  factor 1
#define BTHOME_ID_TANK_LEVEL   0x03   // uint16, factor 0.01, %  (BTHome "humidity")

// ---------------------------------------------------------------------------
// Debug output. Default: USB CDC Serial (Serial), so you can read it with
// `pio device monitor` over the USB cable used for flashing - no CP2102 wiring
// needed for bring-up. USB CDC is available because this project is USB-powered
// (unlike the freezer monitor, which runs on a battery and can't use USB CDC).
// For wall-power debugging after deployment, wire a CP2102/CH340 to Serial1
// (TX = left side position 12 / P0.06) and swap Serial -> Serial1 here.
// ---------------------------------------------------------------------------
#define DBG_PRINT(...)   Serial.print(__VA_ARGS__)
#define DBG_PRINTLN(...) Serial.println(__VA_ARGS__)

// ---------------------------------------------------------------------------
// Scan state (updated from scan callback, read from loop()).
// ---------------------------------------------------------------------------
volatile float    latestLevelPct = 0.0f;
volatile bool     levelValid     = false;
volatile uint32_t lastSeenMs     = 0;

// Full peer address captured from ANY scan report matching TANK_MAC - including
// the primary ad (which has no level name) - so the GATT fallback can connect
// even when the scan-response name never arrives. addr_type is essential:
// Nee-Vo likely uses a random static address; connecting with the wrong type
// fails silently.
bool            tankAddrValid = false;
ble_gap_addr_t  tankAddr;
uint32_t        tankAddrSeenMs = 0;

uint8_t packetId = 0;

// ---------------------------------------------------------------------------
// GATT fallback state machine. Driven by Central connect/disconnect callbacks
// + the UART RX callback + a watchdog in loop(). Single in-flight cycle at a
// time.
// ---------------------------------------------------------------------------
enum GattState {
  GATT_IDLE,
  GATT_CONNECTING,
  GATT_LISTENING,      // connected, UART TXD notifications enabled, waiting for data
};

GattState   gattState           = GATT_IDLE;
uint32_t    gattCycleStartMs    = 0;
uint32_t    gattListenDeadlineMs = 0;
uint32_t    gattLastAttemptMs   = 0;
uint16_t    gattConnHandle      = BLE_CONN_HANDLE_INVALID;

// Adafruit's service-specific UART client - handles discovery of the Nordic
// UART service (6e400001-...) and TXD notifications (6e400003-...) internally.
BLEClientUart neevoUart;

// Forward declarations.
static void publishBTHome(float levelPct);
static bool decodeGattLevel(uint8_t const* data, uint8_t len, float* outLevel);
static void logHex(uint8_t const* data, uint8_t len);
static void applyDecodedLevel(float pct, char const* source);
static void startGattCycle();
static void endGattCycleDisconnect();
static void onCentralConnect(uint16_t conn_handle);
static void onCentralDisconnect(uint16_t conn_handle, uint8_t reason);
static void onUartRx(BLEClientUart& cli);

// ===========================================================================
// Scan callback - fires for each adv OR scan-response report.
// ===========================================================================
void scan_callback(ble_gap_evt_adv_report_t* report)
{
  do {
    // MAC filter. If TANK_MAC is all zeros, skip the filter (match by name).
    bool macMatch = true;
    for (int i = 0; i < 6; i++) {
      if (TANK_MAC[i] != 0x00 && TANK_MAC[i] != report->peer_addr.addr[i]) {
        macMatch = false;
        break;
      }
    }
    if (!macMatch) break;

    // Capture the full peer address (incl. type) from every matching report,
    // even the primary ad without a level name - the GATT fallback needs it.
    // taskENTER/EXIT_CRITICAL is FreeRTOS-safe on this core (the Adafruit nRF52
    // BSP runs FreeRTOS); a torn struct copy here would just fail the connect
    // and retry next cycle, but guarding it is cheap.
    taskENTER_CRITICAL();
    tankAddr       = report->peer_addr;
    tankAddrValid  = true;
    tankAddrSeenMs = millis();
    taskEXIT_CRITICAL();

    // Pull the Complete Local Name. With active scanning the "level:" name
    // arrives on the scan-response report; the primary ad's local name is a
    // diagnostic string with no level.
    uint8_t nameBuf[64];
    uint8_t nameLen = Bluefruit.Scanner.parseReportByType(
        report, BLE_GAP_AD_TYPE_COMPLETE_LOCAL_NAME, nameBuf, sizeof(nameBuf) - 1);
    if (nameLen == 0) break;          // no name in this report; wait for scan response

    nameBuf[nameLen] = 0;
    if (nameLen < 7 || memcmp(nameBuf, "level:", 6) != 0) break;

    // Parse float after "level: " up to next space.
    char* p = (char*)&nameBuf[6];
    while (*p == ' ') p++;
    float pct = strtof(p, &p);

    if (pct < 0.0f || pct > 100.0f) {
      DBG_PRINT("Nee-Vo level out of range: ");
      DBG_PRINTLN(pct);
      break;
    }
    applyDecodedLevel(pct, "scan");
  } while (0);

  // Always resume scanning.
  Bluefruit.Scanner.resume();
}

// ===========================================================================
// BTHome v2 advertisement (Peripheral). Rebuilt with latest level + packet id.
// ===========================================================================
static void publishBTHome(float levelPct)
{
  long levelRaw = (long)lround(levelPct * 100.0f);
  if (levelRaw < 0) levelRaw = 0;
  if (levelRaw > 65535) levelRaw = 65535;

  uint8_t payload[] = {
    BTHOME_UUID16_LO, BTHOME_UUID16_HI,
    BTHOME_DEVICE_INFO,
    BTHOME_ID_PACKET_ID, packetId++,
    BTHOME_ID_TANK_LEVEL,
      (uint8_t)(levelRaw & 0xFF),
      (uint8_t)((levelRaw >> 8) & 0xFF),
  };

  Bluefruit.Advertising.stop();
  Bluefruit.Advertising.clearData();
  Bluefruit.Advertising.addFlags(BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE);
  Bluefruit.Advertising.addData(BLE_GAP_AD_TYPE_SERVICE_DATA, payload, sizeof(payload));
  // Put the device name in the PRIMARY advertisement (not just the scan
  // response) so passive scanners - notably the linux_bt_proxy on the server -
  // see it without having to solicit a scan response. Without this, HA shows a
  // generated name like "NRD52840_Device" instead of "NRF_Tank_Scanner".
  // Payload math: flags(3) + service-data(10) + name-ad(1+1+15=17) = 30 bytes,
  // under the 31-byte legacy adv limit.
  Bluefruit.Advertising.addName();
  // Advertising type: left as the Bluefruit default (connectable + scannable).
  // BTHome is read from the adv service data - HA doesn't need to connect, so
  // non-connectable would be marginally cleaner, but BLE_GAP_ADV_TYPE_ADV_NONCONN_IND
  // isn't exposed by Adafruit core 1.7.0's headers in this config and connectable
  // works fine. Interval units are 0.625 ms; 160 = 100 ms.
  Bluefruit.Advertising.setInterval(160, 160);
  Bluefruit.Advertising.start(0);
}

// ===========================================================================
// Shared: a level (from scan or GATT) was decoded. Update state + log.
// ===========================================================================
static void applyDecodedLevel(float pct, char const* source)
{
  latestLevelPct = pct;
  levelValid     = true;
  lastSeenMs     = millis();
  DBG_PRINT("Nee-Vo level [");
  DBG_PRINT(source);
  DBG_PRINT("]: ");
  DBG_PRINT(pct, 1);
  DBG_PRINTLN('%');
}

// ===========================================================================
// GATT fallback: heuristic decode of raw bytes received over the UART notify
// channel. The exact encoding is UNKNOWN - raw bytes are always logged so the
// real format can be confirmed and this replaced.
//   1. ASCII decimal string (e.g. "56.0", "56")  -> parse
//   2. Single byte in [0,100]                    -> that byte = level %
//   3. uint16 LE in [0,10000], ~whole multiple of 100 -> /100 (level*100)
//   4. uint16 LE in [0,100]                      -> that = level %
// Returns true if a plausible level was found.
// ===========================================================================
static bool decodeGattLevel(uint8_t const* data, uint8_t len, float* outLevel)
{
  if (len == 0 || data == nullptr) return false;

  // 1. ASCII decimal?
  bool printable = true;
  for (uint8_t i = 0; i < len; i++) {
    char c = (char)data[i];
    if (!(c == '.' || c == '-' || c == '+' || (c >= '0' && c <= '9'))) {
      printable = false;
      break;
    }
  }
  if (printable) {
    char buf[16];
    uint8_t n = len < sizeof(buf) - 1 ? len : sizeof(buf) - 1;
    memcpy(buf, data, n);
    buf[n] = 0;
    float v = strtof(buf, nullptr);
    if (v >= 0.0f && v <= 100.0f) { *outLevel = v; return true; }
  }

  // 2. Single byte in [0,100]
  if (len >= 1 && data[0] <= 100) {
    *outLevel = (float)data[0];
    return true;
  }

  // 3. uint16 LE in [0,10000] that's roughly a whole*100
  if (len >= 2) {
    uint16_t u = data[0] | (uint16_t)data[1] << 8;
    if (u <= 10000 && (u % 100) == 0) { *outLevel = u / 100.0f; return true; }
    // 4. uint16 LE in [0,100]
    if (u <= 100) { *outLevel = (float)u; return true; }
  }
  return false;
}

static void logHex(uint8_t const* data, uint8_t len)
{
  for (uint8_t i = 0; i < len; i++) {
    if (data[i] < 0x10) DBG_PRINT('0');
    DBG_PRINT(data[i], HEX);
    DBG_PRINT(' ');
  }
  DBG_PRINT('|');
  for (uint8_t i = 0; i < len; i++) {
    char c = (char)data[i];
    DBG_PRINT((c >= 0x20 && c < 0x7f) ? c : '.');
  }
  DBG_PRINTLN('|');
}

// ===========================================================================
// Central connect / disconnect callbacks.
// ===========================================================================
static void onCentralConnect(uint16_t conn_handle)
{
  gattConnHandle = conn_handle;

  // Discover the Nordic UART service on the Nee-Vo. BLEClientUart handles the
  // 6e400001-... service + 6e400002/6e400003 characteristics internally.
  if (!neevoUart.discover(conn_handle)) {
    DBG_PRINTLN("GATT: Nordic UART service not found");
    endGattCycleDisconnect();
    return;
  }

  // Enable TXD notifications (6e400003-...). The Nee-Vo may push data here
  // spontaneously, or may require a command written to RXD (6e400002) first -
  // protocol unknown. We just listen for GATT_LISTEN_WAIT_MS.
  if (!neevoUart.enableTXD()) {
    DBG_PRINTLN("GATT: enableTXD failed");
    endGattCycleDisconnect();
    return;
  }

  DBG_PRINTLN("GATT: UART TXD enabled - listening");
  gattState           = GATT_LISTENING;
  gattListenDeadlineMs = millis() + GATT_LISTEN_WAIT_MS;
}

static void onCentralDisconnect(uint16_t conn_handle, uint8_t reason)
{
  if (conn_handle != gattConnHandle) return;
  gattConnHandle = BLE_CONN_HANDLE_INVALID;
  gattState      = GATT_IDLE;
  gattLastAttemptMs = millis();

  DBG_PRINT("GATT: disconnected, reason=0x");
  DBG_PRINTLN(reason, HEX);

  // Resume scanning - the central slot is free again.
  Bluefruit.Scanner.start(0);
}

// UART RX callback - fires when the Nee-Vo pushes data on 6e400003.
static void onUartRx(BLEClientUart& cli)
{
  uint8_t buf[128];
  while (cli.available()) {
    int n = cli.read(buf, sizeof(buf));
    if (n <= 0) break;
    DBG_PRINT("GATT uart rx (");
    DBG_PRINT(n);
    DBG_PRINT("B): ");
    logHex(buf, (uint8_t)n);

    float pct;
    if (decodeGattLevel(buf, (uint8_t)n, &pct)) {
      applyDecodedLevel(pct, "gatt-uart");
      endGattCycleDisconnect();              // got a level - done
      return;
    }
  }
}

// ===========================================================================
// GATT cycle control
// ===========================================================================
static void startGattCycle()
{
  if (!tankAddrValid) {
    DBG_PRINTLN("GATT: no captured peer addr yet - cannot connect");
    gattLastAttemptMs = millis();          // back off
    return;
  }

  // Stop scanning to free the central radio slot for the connection.
  Bluefruit.Scanner.stop();
  gattState        = GATT_CONNECTING;
  gattCycleStartMs = millis();

  // Bluefruit.Central.connect() with a captured ble_gap_addr_t (incl. type).
  bool ok = Bluefruit.Central.connect(&tankAddr);
  if (!ok) {
    DBG_PRINTLN("GATT: connect() call failed");
    gattState = GATT_IDLE;
    gattLastAttemptMs = millis();
    Bluefruit.Scanner.start(0);            // resume scanning
  }
}

static void endGattCycleDisconnect()
{
  if (gattConnHandle != BLE_CONN_HANDLE_INVALID) {
    Bluefruit.disconnect(gattConnHandle);  // fires onCentralDisconnect
  } else {
    gattState = GATT_IDLE;
    gattLastAttemptMs = millis();
    Bluefruit.Scanner.start(0);
  }
}

// ===========================================================================
// setup / loop
// ===========================================================================
void setup()
{
  Serial.begin(115200);
  analogReadResolution(14);

  DBG_PRINTLN("Tank Monitor starting");

  // Multi-role: 1 Peripheral (BTHome advertiser) + 1 Central (scanner / GATT).
  Bluefruit.begin(1, 1);
  Bluefruit.setName(BLE_DEVICE_NAME);
  Bluefruit.setTxPower(BLE_TX_POWER);

  // Central callbacks (GATT fallback).
  Bluefruit.Central.setConnectCallback(onCentralConnect);
  Bluefruit.Central.setDisconnectCallback(onCentralDisconnect);

  // Nordic UART client for the GATT fallback. begin() registers it with
  // BLECentral; setRxCallback arms the data handler.
  neevoUart.begin();
  neevoUart.setRxCallback(onUartRx);

  // Initial BTHome packet so HA can discover the device before any Nee-Vo data.
  publishBTHome(0.0f);

  // Central active scanner. useActiveScan() solicits scan responses, which is
  // where the Nee-Vo's "level: ..." name lives.
  Bluefruit.Scanner.setRxCallback(scan_callback);
  Bluefruit.Scanner.setInterval(SCAN_INTERVAL, SCAN_WINDOW);
  Bluefruit.Scanner.useActiveScan(true);
  Bluefruit.Scanner.restartOnDisconnect(true);
  Bluefruit.Scanner.start(0);

  DBG_PRINTLN("Scan started");
}

void loop()
{
  uint32_t now = millis();

  // --- GATT fallback watchdog / trigger ---
#if ENABLE_GATT_FALLBACK
  if (gattState != GATT_IDLE) {
    // Listen-window deadline: disconnect once we've waited for UART data.
    if (gattState == GATT_LISTENING && now >= gattListenDeadlineMs) {
      DBG_PRINTLN("GATT: listen window elapsed - disconnecting");
      endGattCycleDisconnect();
    }
    // Hard watchdog: force-end a hung cycle (e.g. connect never completing).
    if (now - gattCycleStartMs > GATT_TOTAL_TIMEOUT_MS) {
      DBG_PRINTLN("GATT: total timeout - forcing disconnect");
      endGattCycleDisconnect();
    }
  } else {
    bool stale = (!levelValid) || (now - lastSeenMs > GATT_FALLBACK_TRIGGER_MS);
    bool ready = (now - gattLastAttemptMs > GATT_RETRY_INTERVAL_MS);
    if (stale && ready) {
      DBG_PRINTLN("GATT: scan stale - starting fallback cycle");
      startGattCycle();
    }
  }
#endif

  // --- BTHome re-publish on fixed cadence ---
  static uint32_t lastPublish = 0;
  if (now - lastPublish >= ADVERTISE_INTERVAL_MS) {
    lastPublish = now;
    float lvl = levelValid ? latestLevelPct : 0.0f;
    publishBTHome(lvl);
    DBG_PRINT("Publish BTHome level=");
    DBG_PRINT(lvl, 1);
    if (levelValid && (now - lastSeenMs) > STALE_TIMEOUT_MS) {
      DBG_PRINTLN("  (STALE - no Nee-Vo scan in window)");
    } else {
      DBG_PRINTLN();
    }
  }

  delay(1000);   // yields to SoftDevice; scan callbacks keep firing
}
