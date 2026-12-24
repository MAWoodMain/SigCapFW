# SigCap REV A — USB (WebSerial) & Wi-Fi (HTTP/Binary) API Reference

This document specifies the device interfaces intended for browser-based web apps (e.g. hosted on **GitHub Pages** over HTTPS) using:

1. **WebSerial** over native USB Serial/JTAG (`VID 0x303A`, `PID 0x1001`) for initial provisioning (Wi-Fi credentials, hostname, TX power), direct USB capture, calibration, and diagnostics.
2. **Local Network Access (HTTP)** over Wi-Fi (`http://<ip>` or `http://<hostname>.local`) for high-speed binary waveform downloads and ongoing configuration.

---

## 1. USB WebSerial Interface

### Connection Parameters
- **USB filter**: `{ usbVendorId: 0x303A, usbProductId: 0x1001 }` (Espressif USB Serial/JTAG)
- **Baud rate**: `115200` (nominal; native USB CDC ignores baud)
- **Line ending**: `\n` (single LF; avoid `\r\n` which triggers an extra empty prompt in dumb-terminal mode)
- **Prompt**: `sigcap> ` (dumb-terminal safe; avoid asserting RTS/DTR reset sequences)

### Response Framing
- **JSON responses** (`api ...` commands) are always delimited by exact marker lines:
  ```text
  BEGIN_JSON
  {"ok":true,...}
  END_JSON
  ```
  Ignore any lines outside `BEGIN_JSON`..`END_JSON`. Call `api log quiet` after opening to suppress background `INFO` log lines.
- **Binary capture responses** (`api capture ... -f b64`) are delimited by:
  ```text
  BEGIN_SIGCAP_B64
  HDR:<base64 of 68-byte sigcap_bin_header_t>
  D:<base64 of up to 48 bytes of payload>
  ...
  END_SIGCAP_B64
  ```
  Only decode lines beginning with `HDR:` and `D:`, then verify both `header_crc32` and `payload_crc32` (IEEE 802.3 CRC-32).

### WebSerial `api` Commands

| Command | Description |
| --- | --- |
| `api ota pair` / `api ota disable` | USB only. Print a new private pairing key or revoke it. Plain text, never log it. See [authenticated network updates](OTA.md). |
| `api status` | Full device status JSON (chip, fw, flash, PSRAM, power source, temp, Wi-Fi/IP/mDNS, ADC ranges, calibration, last capture ID) |
| `api telemetry get`, `api telemetry on`, `api telemetry off` | Inspect or persist the [UDP broadcast setting](#5-one-second-udp-telemetry) |
| `api log <quiet\|info>` | Suppress or restore background `INFO` logs |
| `api wifi get` | Stored Wi-Fi settings (`ssid`, `has_password`, `autoconnect`, `hostname`, `tx_power_dbm`) and live link status (`ip`, `mdns_name`, `rssi`, `http_url`) |
| `api wifi scan` | Scan 2.4 GHz networks -> `{"ok":true,"networks":[{"ssid","channel","rssi","auth"},...]}` |
| `api wifi b64 <base64_json>` | **Preferred from WebSerial JS** — base64-encoded JSON (immune to spaces, quotes, special chars). Fields: `ssid`, `password`, `hostname`, `autoconnect` (bool), `tx_power_dbm` (8–20, default 13), `connect` (bool, default true). Saves to NVS and connects STA |
| `api wifi set <ssid> [pass] [autoconn] [tx_dbm]` | Positional shorthand to save credentials to NVS and connect STA |
| `api wifi ap [ssid] [pass]` | Start SoftAP (`192.168.4.1`) + mDNS + HTTP API |
| `api wifi clear` | Erase saved Wi-Fi credentials from NVS and power off Wi-Fi |
| `api wifi off` | Stop HTTP server and power off Wi-Fi without erasing saved credentials |
| `api adc regs` | Dump decoded U7/U8 ADS8681W registers and active/tripped alarm flags |
| `api adc config <i_range> <v_range>` | Set `RANGE_SEL_REG` (default `4` = ±2.56 V) and verify readback |
| `api adc clear_alarms` | Clear latched `ALARM_REG` (`0x20`) tripped flags and return verified register dump |
| `api adc testpat` | Verify single-SDO, parity, dual-SDO bit-bang, SPI 1-SDO, and 20 MHz SPI DIO patterns |
| `api cal get` | Return current calibration JSON |
| `api cal zero [i\|v\|both]` | Measure idle offset, save to NVS, return updated calibration |
| `api cal reset` | Erase NVS calibration and restore nominal REV A defaults |
| `api capture [-n N] [-r Hz] [-m bb\|spi1\|dio\|ll] [-s MHz] [-f json\|b64]` | Acquire up to `262144` pairs into PSRAM (high-speed modes run pinned to Core 1) and return JSON summary or CRC-32 framed base64 binary |
| `api selftest` | Run full T1–T11 hardware self-test and return `{ok, total, passed, warned, failed}` |

---

## 2. Wi-Fi HTTP REST & Binary Interface

When connected in STA mode (including automatic reconnection on boot when `autoconnect: true`) or SoftAP mode (`192.168.4.1`), the ESP32-S3 serves port `80` and advertises **mDNS** (`http://<hostname>.local`, default `sigcap-<last4mac>.local`, services `_http._tcp` and `_sigcap._tcp`).

### CORS & Chrome Local Network Access (GitHub Pages HTTPS Support)
Every HTTP response — including wildcard `OPTIONS /*` (`204 No Content`) preflights — includes:
- `Access-Control-Allow-Origin: *`
- `Access-Control-Allow-Methods: GET, POST, PUT, DELETE, OPTIONS`
- `Access-Control-Allow-Headers: Content-Type, Accept, X-Requested-With`
- `Access-Control-Allow-Private-Network: true`
- `Access-Control-Expose-Headers: X-SigCap-Capture-Id, X-SigCap-Header-Bytes, X-SigCap-Sample-Count, X-SigCap-Achieved-Hz, X-SigCap-Payload-CRC32`
- `Cache-Control: no-store`

### Endpoints

| Method & Path | Request Body / Query | Response |
| --- | --- | --- |
| `OPTIONS /*` | — | `204 No Content` with CORS + Private-Network headers |
| `GET /` | — | JSON endpoint discovery list |
| `GET /api/status` | — | Same schema as `api status` (includes `stream_stats` breakdown after continuous streaming) |
| `GET /api/telemetry` | — | Read `enabled`, `port` and `interval_ms` |
| `POST /api/telemetry` | `{"enabled":true}` or `{"enabled":false}` | Save the broadcast setting to NVS |
| `GET /api/wifi` | — | Stored Wi-Fi config (never returns password) + live IP/RSSI/mDNS |
| `GET /api/wifi/scan` | — | Nearby 2.4 GHz AP scan JSON |
| `POST /api/wifi` | `{"ssid","password","hostname","autoconnect","tx_power_dbm","connect"}` | Saves to NVS and asynchronously reconnects (300 ms delay so HTTP response completes cleanly) |
| `DELETE /api/wifi` | — | Clears saved NVS Wi-Fi credentials |
| `GET /api/adc/regs` | — | Decoded U7/U8 registers and active/tripped alarms |
| `GET /api/adc/read?n=5` | `n` in `1..64` | Immediate readings (`i_code`, `v_code`, `i_adc_mv`, `v_adc_mv`, `i_amps`, `v_volts`, `tconv_ns`) |
| `POST /api/adc/config` | `{"i_range":4,"v_range":4}`, `{"reset_defaults":true}`, or `{"clear_alarms":true}` | Updated register dump JSON |
| `POST /api/adc/testpat` | — | `{"ok":true,"current_ok":true,"voltage_ok":true}` |
| `GET /api/cal` | — | Current calibration JSON |
| `POST /api/cal` | `{"action":"zero"\|"scale"\|"reset"\|"set", ...}` | Updated calibration JSON |
| `POST /api/capture` | `{"count":4096,"rate_hz":100000,"mode":"ll","sclk_hz":20000000}` | Captures into PSRAM on Core 1; returns JSON summary + `capture_id` |
| `GET /api/capture/stream` | `?count=512&rate_hz=20000&mode=ll&sclk_hz=26666667&osr=0` | Single-round-trip burst capture + raw binary stream (`osr`: `0=auto`, `1=raw`, `2..64=explicit`; response carries `X-SigCap-OSR`) |
| `GET /api/stream/continuous` | `?rate_hz=80000&chunk=3200&sclk_hz=26666667&osr=0` | Gapless Core-1 IRAM `ccount`-polled sampler + Core-0 2-stage ring (64 KiB SRAM + 1 MiB PSRAM) continuous HTTP chunked binary stream (`500..320000 Hz`, `chunk 64..8192`, `osr 0=auto / 1=raw / 2..64`; verified **0-drop up to 320 kSPS/ch** over 30 s soaks, `4×` OSR @ 80 kSPS, `3×` @ 100 kSPS, up to `64×` @ 5 kSPS — see [docs/SAMPLING.md](SAMPLING.md)) |
| `GET /api/capture/last` | — | JSON summary of last capture in PSRAM |
| `GET /api/capture/binary` | — | Raw `application/octet-stream`: 68-byte LE header + `4 * N` bytes LE sample pairs |
| `GET /api/capture/csv` | — | `text/csv` with metadata comments + scaled samples |
| `POST /api/selftest` | — | Runs T1–T11 hardware self-test, returns JSON summary |
| `POST /api/reboot` | — | Returns `{"ok":true,"rebooting":true}` then restarts after 250 ms |

---

## 3. Binary Capture Format (`sigcap_bin_header_t`, 68 bytes, Little-Endian)

Used identically by both `GET /api/capture/binary` (raw bytes) and USB `api capture -f b64` (base64):

| Offset | Type | Field | Notes |
| --- | --- | --- | --- |
| `0` | `uint32` | `magic` | `0x50434753` (`"SGCP"`) |
| `4` | `uint16` | `header_bytes` | `68` |
| `6` | `uint16` | `format_version` | `1` |
| `8` | `uint32` | `sample_count` | Number of `(I, V)` pairs following header |
| `12` | `uint32` | `requested_rate_hz` | Requested sample rate per channel (`0` = max) |
| `16` | `uint32` | `achieved_rate_hz` | Measured achieved rate per channel |
| `20` | `uint32` | `dropped_samples` | Late/dropped intervals |
| `24` | `int32` | `iv_skew_ns` | Measured I→V conversion start skew (`0` for simultaneous SPI/LL) |
| `28` | `uint16` | `i_range_reg` | U7 `RANGE_SEL_REG` (`4` = ±2.56 V) |
| `30` | `uint16` | `v_range_reg` | U8 `RANGE_SEL_REG` (`4` = ±2.56 V) |
| `32` | `uint8` | `capture_mode` | `0=bb`, `1=spi1`, `2=dio`, `3=ll` |
| `33` | `uint8` | `flags` | Bit 0: `cal_valid` |
| `34` | `uint16` | `cal_version` | `1` |
| `36` | `float32` | `i_zero_code` | Nominal `32768.0` |
| `40` | `float32` | `i_v_per_a` | Nominal `0.04083333` V/A |
| `44` | `float32` | `i_polarity` | `+1.0` or `-1.0` |
| `48` | `float32` | `v_zero_code` | Nominal `32768.0` |
| `52` | `float32` | `v_v_per_v` | Nominal `0.00415800` V/V (`2/481`) |
| `56` | `float32` | `v_polarity` | `+1.0` or `-1.0` |
| `60` | `uint32` | `payload_crc32` | IEEE 802.3 CRC-32 of payload bytes `[68 .. 68 + 4*sample_count)` |
| `64` | `uint32` | `header_crc32` | IEEE 802.3 CRC-32 of header bytes `[0 .. 64)` |

**Payload** (immediately starting at byte `68`): `sample_count` interleaved pairs of `<uint16 current_code, uint16 voltage_code>` (little-endian).

**Conversion in JS**:
```js
const signalV = ((code - zeroCode) * rangeSpanV) / 65536; // rangeSpanV = 5.12 for range_reg 4
const value   = polarity * (signalV / vPerUnit);
```

---

## 4. Note on Wi-Fi TX Power & USB 5 V Rail
During REV A bring-up on USB power, full-power Wi-Fi TX calibration briefly tripped the ADS8681W `TRP_VDD_L_FLAG` (`AVDD < ~4.55 V`). Firmware defaults Wi-Fi max TX power to **`13 dBm`** (`tx_power_dbm` configurable `8..20 dBm` in NVS/API) and isolates high-rate captures to **Core 1** while Wi-Fi/HTTP run on **Core 0**.

## 5. One-second UDP telemetry

Firmware 0.7.0 adds optional IPv4 broadcast to **255.255.255.255 UDP port 49321**. **Broadcast is on by default** for new devices and upgrades without a saved preference. A saved off setting stays off after upgrades. Use `api telemetry off` over USB before joining an untrusted LAN. Anyone on the segment may receive the unencrypted readings and device MAC. The HTTP API has no authentication. The setting survives a restart and applies across Wi-Fi network changes.

Use `api telemetry on` or `api telemetry off` over USB, or send a JSON boolean to the HTTP endpoint. Configure before opening a continuous stream, which occupies the HTTP server and ADC lock. Both `api status` and `GET /api/status` include a `telemetry` object.

```sh
curl -H 'Content-Type: application/json' -d '{"enabled":true}' http://sigcap-xxxx.local/api/telemetry
```

Each UDP datagram contains one JSON object. Listen locally with Python 3.

```python
import json, socket
with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as sock:
    sock.bind(("", 49321))
    while True:
        packet, (ip, _) = sock.recvfrom(1024)
        row = json.loads(packet)
        if row.get("device") == "SigCap":
            print(ip, row["id"], row["seq"], row.get("watts"), row["wh"], row["covered_s"])
```

### Measurement windows

- In `idle` mode both ADCs convert together at a nominal 4,000 pairs/s. The ADC timer uses the normal bit-bang pins and leaves the last capture buffer intact. Foreground captures and configuration changes take priority and can interrupt metering.
- In `stream` mode the idle timer stops. The HTTP reader accumulates every outgoing pair on Core 0, splitting chunks at one-second boundaries. Delivery can lag by a chunk. The reader skips metering when the PSRAM ring is over half full. A bounded queue separates acquisition from the UDP sender.
- A full window contains `rate` sample pairs. Mode changes can produce additional short windows. A valid short window contributes energy in proportion to its duration. Windows flagged invalid contribute neither energy nor measured time. Interruptions, including stream transitions, can leave uncovered time.
- Use `delta_wh` for the signed energy of a valid window. Sum it once per unique window. For two packets from the same device and boot, **average watts = 3600 × change in wh / change in covered_s** when the denominator is positive. This also works across lost network packets. Compare measured time with elapsed time to detect gaps. Values reset on reboot. Totals include only windows processed by the sender, including those processed while Wi-Fi is disconnected.

| Fields | Meaning |
| --- | --- |
| `device`, `id`, `fw` | SigCap, 12 hexadecimal MAC digits, firmware version |
| `seq`, `uptime`, `rssi` | Window sequence, seconds since boot at window close, station signal in dBm (0 in AP mode) |
| `mode`, `rate`, `samples`, `duration_us` | Source, pairs/s, pairs accumulated, nominal duration of those pairs |
| `valid`, `complete`, `calibrated` | Usable window, valid full second, saved calibration in use (otherwise nominal) |
| `drops`, `skipped` | Acquisition drops reported by the stream and skipped telemetry pairs or idle ticks |
| `wh`, `covered_s` | Cumulative signed watt-hours and corresponding seconds of valid measurements |
| `vrms`, `irms`, `v_dc`, `i_dc` | Total RMS and mean voltage (V) and current (A) |
| `watts`, `va`, `pf` | Mean of simultaneous V × I, product of RMS values, signed real/apparent power ratio (0 for zero VA) |
| `hz`, `delta_wh` | Voltage frequency from rising crossings (0 below 5 V AC RMS or with fewer than two crossings), signed watt-hours in this window |

Invalid windows omit the RMS, DC, power, frequency and incremental energy fields. UDP delivery is best effort. A gap in `seq` may indicate local queue pressure or a missed datagram. A falling uptime suggests a restart. Keep totals separate for each device and boot.

### Continuous stream gap positions (0.7.2)

Request `GET /api/stream/continuous?rate_hz=20000&chunk=800&gap_format=3`.
Check the CRC-protected SGCP version at offset 6. Older devices ignore the
query and return v2, whose drop reports cannot reliably locate a loss.

Version 3 keeps the 68-byte prologue and 16-byte little-endian SCHK header.
Each payload contains one contiguous run. Read the actual pair count even
when shorter than the requested maximum. Zero-based sample positions advance
by retained counts only. A loss belongs immediately before the first pair
of the frame that reports it. No placeholder samples are inserted.

| Offset | Type | Meaning |
|---|---|---|
| 0 | u32 | SCHK magic |
| 4 | u32 | Frame sequence starting at 1 |
| 8 | u16 | Payload pair count |
| 10 | u16 | Missing pairs, capped at 65535 |
| 12 | u32 | Full missing pair count, capped at UINT32_MAX. Use the prologue for sample rate. |

Without negotiation v2 keeps the delivery rate at offset 12 and the capped
count at offset 10. Both modes split at boundaries on this firmware.
Terminal losses without a subsequent retained pair cannot be marked in a
payload. Device statistics include losses even when those frames never arrive.

The two sparse boundary queues use 8 KiB internal RAM and 64 KiB PSRAM.
If a queue fills, the producer counts further rejected pairs and carries
the loss forward until it can publish a boundary safely.

### Recovery and diagnostics (0.7.3)

- USB `api status` and HTTP `GET /api/status` add `largest_internal_bytes`, `min_internal_bytes` (low water mark for byte-addressable internal RAM) and `task_count`. Compare snapshots in the same operating mode after the client disconnects. Startup errors log the failing stage and memory state over USB.
- A stream stops its workers before freeing their buffers. If a worker fails to acknowledge shutdown within two seconds, or a stuck SPI transaction prevents safe teardown, the instrument logs a fault and restarts with the ADC still reserved. A restart interrupts recording and resets volatile counters. Clients must start a new timeline after any disconnect. No wire format changes.
- A station that loses its connection retries after 1, 2, 4, 8, 16, 32 and then 60 seconds between attempts. Provisioning can still time out while unattended retries continue. Receiving an address clears the delay. Stopping Wi-Fi or switching to AP mode cancels pending retries. The most recent disconnect reason remains visible after automatic recovery.
