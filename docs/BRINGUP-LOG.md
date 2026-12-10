# SigCap REV A — Hardware Bring-Up Log

## 2026-12-10 — First Prototype Hardware Verification (ESP32-S3 Perspective)

- **Firmware repo**: `/home/matt/code/SigCap` (ESP-IDF `v5.5.6`, target `esp32s3`)
- **Board**: `SigCap REV A` (`MAWoodMain/SigCapHW`), USB-powered (mains disconnected), no UART0 (J5) connected
- **USB interface**: `/dev/serial/by-id/usb-Espressif_USB_JTAG_serial_debug_unit_1C:29:04:C3:CD:5C-if00` (`/dev/ttyACM0`, VID:PID `303a:1001`)
- **Automated bring-up result**: **20 / 20 PASS, 0 WARN, 0 FAIL**

### 1. Platform, Memory, Power Mux & USB Console
- **Flashing & console**: Automatic download and hard reset succeeded over native USB Serial/JTAG with no manual BOOT/RST button presses required (`460800` baud, `1504 kbit/s` effective). Console runs exclusively on `CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG=y` with `CONFIG_ESP_CONSOLE_SECONDARY_NONE=y` (UART0 disabled).
- **Chip**: `ESP32-S3 (QFN56) rev v0.2`, 2 cores @ 240 MHz, 40 MHz XTAL, MAC `1C:29:04:C3:CD:5C`, die temp `25.8–26.8 °C`.
- **Flash**: `4,194,304` bytes (`4.00 MB`, XMC, JEDEC `0x464016`), 40 MHz DIO — **PASS**.
- **PSRAM**: `2,097,152` bytes (`2.00 MB`, AP_3v3), 40 MHz Quad — boot test OK; 512 KiB pattern/walking-bit/address-hash memtest **0 errors**, `7.6 MB/s` write / `13.0 MB/s` read — **PASS**.
- **Power mux (`GPIO1`)**: Read `0` (`USB VIN2 selected`) — **PASS**.
- **BOOT strap (`GPIO0` / `SW2`)**: PCB has no external pull-up on `GPIO0`; keeping the ESP32-S3 internal pull-up enabled in `sigcap_platform_init()` yields `GPIO0 = 1` (released) cleanly — **PASS**.
- **NVS persistence**: Scratch write/commit/read/erase verified — **PASS**.
- **ESP-only restart recovery**: Verified across flashing and software reset (`reboot`); ADCs retain prior state (including `DEVICE_ADDR = 1`) and firmware cleanly re-applies and verifies defaults on every boot.

### 2. Dual ADS8681W (U7 Current & U8 Voltage) Digital Verification
- **Idle pin sanity (`CS = 1`)**: Both U7 and U8 idle at `RVS = 1, SDO0 = 0, SDO1 = 0`.
- **RVS handshake**: Both drop `RVS` low on `CS` falling and return `RVS` high after `CS` rising (`t_conv` measured `141–758 ns` depending on polling phase, well within timeout).
- **Register read/write & scratch check**:
  - `DEVICE_ID_REG` reads `0x0010` at `0x00` and `DEVICE_ADDR[3:0]` at `0x02`; scratch test `0xA -> 0xA`, `0x5 -> 0x5`, restore `0x1 -> 0x1` passed independently on both U7 and U8.
  - Explicit REV A bring-up configuration (`SDI_CTL=0x0000`, `SDO_CTL=0x0000`, `DATAOUT_CTL=0x0000`, `RANGE_SEL=0x0004` ±2.56 V internal reference) verified via readback on both U7 and U8.
- **SDO-1 electrical continuity (GPO test)**: Driving `SDO_CTL_REG` GPO mode (`0x0200` / `0x1200`) toggled `GPIO6` (U7) and `GPIO13` (U8) `0 -> 1` cleanly — **PASS**.
- **Test patterns & parity**: All four fixed patterns (`ALL_0 = 0x0000`, `ALL_1 = 0xFFFF`, `ALT_0_1 = 0x5555`, `ALT_00_11 = 0x3333`) matched **bit-for-bit** across:
  1. Single-SDO bit-bang (`1 MHz`)
  2. Dual-SDO bit-bang (`1 MHz`)
  3. Hardware SPI Single-SDO (`10 MHz`)
  4. Hardware SPI Dual-SDO half-duplex DIO (`20 MHz`, ESP output drivers physically disabled on `SDO-0`/`SDO-1`)
  - 32-bit flagged + even-parity frames (`DEV_ADDR_INCL | RANGE_INCL | PAR_EN`) verified with `range = 0x4`, `adc_par = 1`, `frm_par = 1` on both U7 and U8.

### 3. Idle Analog Performance & Spectral Findings (Mains Disconnected, USB Power)
At ±2.56 V range (`78.125 µV/count`), 1024–4096 pairs:
- **Current (U7 / AMC3302)**:
  - Idle DC offset: **−0.35 to −0.46 mV** at ADC (`−0.009 to −0.011 A` nominal) — well inside uncalibrated offset budget.
  - Wideband RMS noise: **~1.91–2.06 mVrms** (`24–27 counts`, `~47–51 mArms`).
  - Low-frequency (`< 500 Hz`) band RMS at 250 kSPS: **~209 µVrms** (`~5.1 mArms`).
- **Voltage (U8 / AMC3330)**:
  - Idle DC offset: **−0.41 to −0.55 mV** at ADC (`−0.10 to −0.13 V` nominal) — well inside uncalibrated offset budget.
  - Wideband RMS noise: **~4.24–4.54 mVrms** (`55–58 counts`, `~1.04–1.08 Vrms`).
  - Low-frequency (`< 500 Hz`) band RMS at 250 kSPS: **~133 µVrms** (`~32 mVrms`).
- **Multi-rate FFT aliasing analysis (`200`, `250`, `350 kSPS`, CRC-32 verified binary exports)**:
  - Voltage U8 exhibits a dominant narrowband tone aliasing to `30.66 kHz` (@ 200 kSPS), `119.32 kHz` (@ 250 kSPS), and `69.99 kHz` (@ 350 kSPS) -> solves uniquely to **`630.6 kHz`**.
  - Current U7 exhibits a smaller tone aliasing to `18.79 kHz` (@ 200 kSPS), `118.84 kHz` (@ 250 kSPS), and `81.78 kHz` (@ 350 kSPS) -> solves uniquely to **`618.8 kHz`**.
  - **Root cause**: TI AMC3302 / AMC3330 internal input-stage **chopper frequency is `f_CLKIN / 32 = 20 MHz / 32 = 625 kHz` (±1% per part)**. Because the analog path bandwidth is ~230–240 kHz (`-3 dB`), the 625 kHz chopper ripple passes through at ~2–4 mVrms and aliases into baseband when sampled below 1.25 MSPS. This independently confirms that **both AMC3302 (U1) and AMC3330 (U2) isolated DC/DC + modulator stages, the OPA2320 buffers, and the LM27762 ±2.5 V rails are powered and operating properly**.

### 4. Throughput & Channel Skew Benchmark (Dual Simultaneous Capture into PSRAM)

| Mode | SCLK | Requested | Achieved | Dropped | Timeouts | Min / Max Period | I→V Skew |
| --- | --- | --- | --- | --- | --- | --- | --- |
| `bitbang-1sdo` | 1 MHz | 1 kSPS | 1,001 SPS | 0 | 0 | 983 / 1000 µs | 24.2 µs |
| `spi-1sdo` | 10 MHz | 10 kSPS | 10,000 SPS | 0 | 0 | 99.9 / 122.7 µs | 0 ns (simultaneous `GPIO.out_w1ts`) |
| `spi-2sdo-dio` (IDF driver) | 20 MHz | 50–100 kSPS | 44.4 kSPS | (driver ceiling) | 0 | 22.3 / 41.7 µs | 0 ns |
| `spi-2sdo-ll` (direct LL) | 20 MHz | 100 kSPS | 99,907 SPS | 0 | 0 | 9.98 / 11.90 µs | 0 ns |
| `spi-2sdo-ll` (direct LL) | 20 MHz | 250 kSPS | 249,284 SPS | 1 | 0 | 3.76 / 8.80 µs | 0 ns |
| `spi-2sdo-ll` (direct LL) | 20 MHz | Max | **385,052 SPS/ch** | 0 | 0 | 2.43 / 8.76 µs | 0 ns |
| `spi-2sdo-ll` (direct LL) | 26.7 MHz | Max | **428,093 SPS/ch** | 0 | 0 | 2.28 / 9.45 µs | 0 ns |

- Framed binary export (`b64` with `D:` line prefix + IEEE CRC-32) verified 100% lossless over USB across 4096-pair captures (`1 kSPS`, `200 kSPS`, `250 kSPS`, `350 kSPS`).

### 5. Wi-Fi RF & USB Power Rail Observation
- **`wifi scan`**: Detected **12** 2.4 GHz APs (`-64 dBm` to `-96 dBm`), confirming ESP32-S3 RF front-end and PCB antenna operate normally.
- **`wifi ap SigCap-REV-A`**: SoftAP (`192.168.4.1`) + HTTP server (`/status`, `/capture`) started and stopped cleanly (`wifi off`).
- **Important hardware finding (`ALARM_REG` AVDD droop under Wi-Fi TX on USB power)**:
  - Before enabling Wi-Fi, both U7 and U8 reported `ALARM_REG (0x20) = 0x0000` (all active and tripped alarms clear).
  - After running `wifi scan` on USB power, both U7 and U8 latched `ALARM_REG = 0x0081` (`TRP_VDD_L_FLAG = 1`, `OVW_ALARM = 1`, while `ACTIVE_VDD_L_FLAG = 0`).
  - Interpretation: The brief Wi-Fi TX calibration current pulse on USB power transiently drooped the 5 V `AVDD` rail below the ADS8681W low-AVDD alarm threshold (~4.55 V), without browning out the 3.3 V ESP rail. Keep Wi-Fi off during precision ADC captures on USB power (or validate rail droop with shorter USB cable / IRM-05-5 supply / scope probe on +5 V).

---

## 2026-12-10 — v0.2.0 USB WebSerial JSON & Wi-Fi HTTP/Binary API Verification

- **USB WebSerial JSON API (`api ...`)**: Verified `api log quiet`, `api status`, `api wifi get`, `api wifi scan` (11 APs), `api wifi b64` (NVS persistence with spaces/quotes in SSID, password never echoed), `api wifi clear`, `api adc regs`, `api adc testpat`, `api cal get`, `api capture -f json` (`99,887 SPS/ch`, `0` drops, `0 ns` skew), and `api capture -f b64` (`2048` pairs, CRC-32 `0x9B02B1B5`).
- **Over-the-air Wi-Fi HTTP + Local Network Access (`sigcap-cd5c` @ `192.168.4.1`)**:
  - `OPTIONS /api/capture` (with `Origin: https://mawoodmain.github.io`, `Access-Control-Request-Private-Network: true`): **`204 No Content`** with `Access-Control-Allow-Origin: *` and `Access-Control-Allow-Private-Network: true`.
  - **mDNS**: `sigcap-cd5c.local` resolved to `192.168.4.1` via Linux Avahi (`getent hosts`).
  - **TX power fix for USB 5 V rail**: Defaulting Wi-Fi max TX power to **`13 dBm`** eliminated the USB `AVDD` droop — both ADCs reported `ALARM_REG = 0x0000` (`TRP_VDD_L_FLAG = 0`) during active Wi-Fi SoftAP + HTTP operation on USB power.
  - **Core-1 isolated capture during live Wi-Fi**: `POST /api/capture` (`65,536` pairs @ `200 kSPS` LL Dual-SDO) achieved `199,816 SPS/ch` with `0 ns` CS skew and unchanged idle noise (`2066 µVrms` U7, `4407 µVrms` U8).
  - **Raw binary download**: `GET /api/capture/binary` transferred `262,212` bytes (`68 B` header + `262,144 B` payload) in `804.5 ms` (`0.31 MB/s`) with both `header_crc32` and `payload_crc32` (`0x3FA5FFE3`) verified.
  - **CSV & REST endpoints**: Verified `GET /api/capture/csv`, `GET /api/adc/regs`, `GET /api/adc/read`, `POST /api/adc/testpat`, `GET /api/cal`, `GET /api/wifi`, and `GET /api/wifi/scan`.

