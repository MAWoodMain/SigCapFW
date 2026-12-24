# SigCap REV A — ESP-IDF Firmware

ESP-IDF firmware for **SigCap REV A** ([MAWoodMain/SigCapHW](https://github.com/MAWoodMain/SigCapHW)).

**[Firmware updates through Home Assistant](docs/OTA.md)** require a one-time USB migration from the original single-slot layout.

All flashing, diagnostics, Wi-Fi provisioning, and capture run over **native USB Serial/JTAG** (USB-C J4, GPIO19/20; **no UART0 / J5 required**) and an optional **Wi-Fi HTTP REST + raw binary API** with **mDNS** (`sigcap-<mac>.local`), **CORS**, and **Chrome Local Network Access** (`Access-Control-Allow-Private-Network: true`) ready for web apps hosted on HTTPS (e.g. GitHub Pages).

- **Browser Web Flasher & Label Printer (easiest way to flash & label over USB-C)**: [https://mawoodmain.github.io/SigCapFW/](https://mawoodmain.github.io/SigCapFW/)
- **Companion Web App (`SigCapSW`)**: [https://mawoodmain.github.io/SigCapSW/](https://mawoodmain.github.io/SigCapSW/)
- **Headless CLI & Python SDK (`SigCapCLI`)**: [https://github.com/MAWoodMain/SigCapCLI](https://github.com/MAWoodMain/SigCapCLI)
- **End-to-End Sampling & Data Pipeline (ADC → Wi-Fi / USB, Timing Diagrams & Benchmarks)**: [docs/SAMPLING.md](docs/SAMPLING.md)
- [1 Hz UDP telemetry](docs/API.md#5-one-second-udp-telemetry) reports power and energy from the preceding second when idle or streaming. Broadcast is enabled by default on Wi-Fi. Use `api telemetry off` to disable it before joining an untrusted network.
- Full USB (WebSerial) & Wi-Fi (HTTP/Binary) protocol spec: [docs/API.md](docs/API.md)
- Hardware bring-up observations: [docs/BRINGUP-LOG.md](docs/BRINGUP-LOG.md)

## Flashing & Unit Labeling (Recommended)

The easiest way to flash a SigCap unit is directly from Chrome, Edge, or Brave using the hosted **Web Firmware Flasher**:

👉 **[https://mawoodmain.github.io/SigCapFW/](https://mawoodmain.github.io/SigCapFW/)**

1. **Disconnect AC mains** and plug SigCap REV A into your computer via **USB-C (J4)** — no ESP-IDF toolchain or external USB-UART adapter is required.
2. Click **Flash Latest Firmware** to install the latest CI-built image over WebSerial (existing NVS Wi-Fi credentials and ADC calibration are preserved unless *Erase device* is selected).
3. **Print a unit label:** Immediately after flashing, use the built-in **Unit Label Generator & Thermal Printer** on the same page. Click **Read Attached Unit (USB-C)** to pull the board's MAC address, mDNS hostname (`sigcap-xxxx.local`), revision, and BNC calibration directly over WebSerial, generating a 300 DPI nameplate with the OSHW mark and a QR code linking straight to `SigCapSW` (`?host=sigcap-xxxx.local`). Supports **DYMO S0722430 / 99014** (`54 × 101 mm` self-adhesive) and **S0929100 / 30374** (`51 × 89 mm` card stock) via browser printing, direct WebUSB printing to a DYMO LabelWriter 450, or raw `.dymo` / 300 DPI `.png` download.

## Toolchain & SDK

- **ESP-IDF version**: `v5.5.6`
- **Managed component**: `espressif/mdns` (`^1.8.0`)
- **Target**: `esp32s3` (`ESP32-S3-MINI-1-N4R2`: 4 MB 40 MHz DIO Flash, 2 MB 40 MHz Quad PSRAM)
- **Console**: Native USB Serial/JTAG only (`CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y`, `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y`)

## Hardware Pinout (REV A)

| Signal | Current ADC (U7, SPI2) | Voltage ADC (U8, SPI3) | Direction (ESP) |
| --- | --- | --- | --- |
| `SCLK` | GPIO4 | GPIO12 | Output |
| `SDI` | GPIO7 | GPIO14 | Output |
| `SDO-0` (Dual D) | GPIO5 | GPIO11 | **Input only** |
| `SDO-1` (Dual Q) | GPIO6 | GPIO13 | **Input only** |
| `CONVST/CS` | GPIO17 | GPIO10 | Output (active low) |
| `RVS` | GPIO16 | GPIO15 | Input |

Board signals: `GPIO1` = TPS2116 power mux `ST` (`0` = USB, `1` = IRM-05-5), `GPIO0` = `BOOT` (`SW2`, internal pull-up enabled), `GPIO19/20` = Native USB D−/D+, `GPIO26` = reserved for module PSRAM.

> **Safety**: Test initial firmware on USB power with mains disconnected. Both ADC `RST` pins are pulled high with no ESP GPIO connection — software reset or flashing does not reset the ADCs, so firmware explicitly rewrites and verifies ADC configuration on every boot.

## Build, Flash, and Monitor (USB-only)

```bash
. /home/matt/esp/esp-idf/export.sh
idf.py set-target esp32s3
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

If automatic USB bootloader entry fails, hold **SW2 (BOOT)**, tap **SW1 (RST)**, release **BOOT**, run `idf.py -p /dev/ttyACM0 flash`, then tap **SW1 (RST)**.

## Host Unit Tests

Pure-C ADS8681W command packing, dual-SDO unpacking, even-parity verification, unit scaling, and CRC-32 framing tests run natively on Linux:

```bash
make -C test_host
```

## Quick Start: USB Provisioning → Wi-Fi HTTP API

```bash
# Machine JSON API (identical schema over WebSerial USB and Wi-Fi HTTP):
api status
api wifi scan
# Base64-encoded JSON (safe for spaces/quotes in SSID/password from WebSerial):
api wifi b64 eyJzc2lkIjoiTXlOZXR3b3JrIiwicGFzc3dvcmQiOiJzZWNyZXQiLCJhdXRvY29ubmVjdCI6dHJ1ZX0=

# Once connected, access over local network (HTTP port 80, CORS + Local Network Access enabled):
#   GET  http://<ip>/api/status        (or http://sigcap-xxxx.local/api/status)
#   POST http://<ip>/api/capture       {"count":4096,"rate_hz":100000,"mode":"ll"}
#   GET  http://<ip>/api/capture/binary
#   GET  http://<ip>/api/capture/csv
```

See [docs/API.md](docs/API.md) for the complete WebSerial and HTTP endpoint & binary header reference.

## Publishing a firmware release

The existing version-tag build remains available. Alternatively, add release notes under `docs/releases/vX.Y.Z.md` and set the merge commit title on main to exactly `Release SigCapFW vX.Y.Z`. The version must match `SIGCAP_FW_VERSION`. This opt-in job publishes the images deployed to Pages after tests, build, deployment and checksum verification. It refuses to reuse a tag or publish a superseded commit.
