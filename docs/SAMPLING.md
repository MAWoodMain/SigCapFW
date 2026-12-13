# SigCap REV A — End-to-End Data Acquisition & Transport Pipeline

This document describes the complete SigCap REV A data pipeline from the isolated analog front-end and dual 16-bit SAR ADCs all the way through ESP32-S3 dual-core buffering to **Wi-Fi HTTP** (continuous gapless streaming and single-shot binary/CSV) and **USB-C WebSerial** (CRC-32 Base64 framed block captures and JSON control).

### Source Map
| File | Responsibility |
| --- | --- |
| `main/ads8681w.c` / `ads8681w_proto.c` | ADS8681W register setup, `RANGE_SEL`, alarm handling, Dual-SDO (`SPI-2SDO` / DIO) mode |
| `main/sigcap_stream.c` | Core-1 IRAM `ccount`-paced continuous sampler, evenly-spaced OSR, 2-stage SPSC rings |
| `main/sigcap_capture.c` | Single-shot block capture (up to `262,144` pairs into `1 MiB` PSRAM), `SGCP` framing, USB Base64 emitter |
| `main/sigcap_http.c` | Wi-Fi HTTP REST API, `/api/stream/continuous`, `/api/capture/stream`, `/api/capture/binary|csv`, CORS + LNA |
| `main/sigcap_cli.c` | Native USB-C Serial/JTAG command parser (`api ...`), `BEGIN_JSON`/`BEGIN_SIGCAP_B64` framing |
| `main/sigcap_state.c` | Shared `sigcap_state_lock()` mutex, NVS calibration, ADC ownership |
| `sdkconfig.defaults` | 240 MHz CPU, 80 MHz Quad PSRAM, LwIP TCP buffers, `CONFIG_ESP_INT_WDT_CHECK_CPU1=n` |

---

## 1. End-to-End Pipeline Architecture (ADC → Network & USB)

SigCap supports three waveform data paths sharing the same dual-ADC front-end and `1 MiB` PSRAM capture buffer, arbitrated by `sigcap_state_lock()` so HTTP and USB never contend on the SPI buses:

1. **Continuous Gapless Stream over Wi-Fi (`GET /api/stream/continuous`):** Unbounded duration, up to **320 kSPS/ch (10.24 Mbps)** with **0 drops** and sub-100 ns jitter via a 2-stage lock-free SPSC ring (Core-1 Internal SRAM → Core-0 PSRAM → LwIP TCP).
2. **Single-Shot Block Capture over Wi-Fi (`POST /api/capture` + `/api/capture/binary|csv` or `GET /api/capture/stream`):** Captures `64..262,144` pairs into PSRAM on Core 1, computes IEEE CRC-32 over header and payload, and serves raw binary or scaled CSV.
3. **Single-Shot Block Capture & Provisioning over USB-C (`api capture -f b64`):** Captures `64..262,144` pairs into the same PSRAM buffer on Core 1, computes IEEE CRC-32, and emits line-delimited Base64 (`BEGIN_SIGCAP_B64` … `END_SIGCAP_B64`) over native ESP32-S3 USB Serial/JTAG CDC-ACM (`VID 0x303A / PID 0x1001`).

```mermaid
flowchart LR
    subgraph AFE["1. Isolated Analog Front-End"]
        SHUNT["Current Shunt -> AMC3302 (Isolated Diff Amp)"]
        DIV["Mains Divider -> AMC3330 (Isolated Diff Amp)"]
    end

    subgraph ADC["2. Dual 16-bit SAR ADCs"]
        U7["U7 ADS8681W (Current · SPI2 · GPIO4/5/6/7/16/17)"]
        U8["U8 ADS8681W (Voltage · SPI3 · GPIO10-15)"]
    end

    subgraph C1["3. Core 1 — Deterministic Acquisition (IRAM + Internal SRAM)"]
        CONT["Continuous Path: stream_core1_poll_loop (ccount-paced, SysTick masked, OSR 1x..64x)"]
        SHOT["Single-Shot Path: sigcap_capture_run (LL-2SDO / DIO / SPI1 / BB, OSR 1x..64x)"]
    end

    subgraph MEM["4. Shared Lock-Free / Mutex Memory"]
        SRAM["Stage-1 Ring: 64 KiB Internal SRAM (16,384 pairs · 51 ms @ 320 kSPS)"]
        PSRAM["1 MiB PSRAM Buffer (262,144 pairs · Stage-2 Ring OR Single-Shot Store)"]
    end

    subgraph C0["5. Core 0 — Framing & Transport"]
        DRAIN["stream_core0_drain_task (2 ms memcpy)"]
        HTTP_S["HTTP Continuous Stream (68 B SGCP + 16 B SCHK chunks)"]
        HTTP_B["HTTP Binary / CSV (68 B SGCP + payload CRC-32)"]
        USB_B64["USB CLI Base64 Emitter (BEGIN_SIGCAP_B64 · 48 B/line)"]
    end

    subgraph IO["6. Host Interfaces"]
        WIFI["Wi-Fi 802.11n + LwIP TCP (HTTP :80 + mDNS + CORS/LNA)"]
        USB["USB-C Native Serial/JTAG (CDC-ACM 0x303A:0x1001)"]
    end

    subgraph CLIENTS["7. Clients"]
        SW["SigCapSW (Browser Web App / WebSerial / Fetch)"]
        CLI["SigCapCLI (Python SDK / Headless CLI)"]
    end

    SHUNT --> U7
    DIV --> U8
    U7 <-->|"26.67 MHz DIO + Sync CS"| CONT
    U8 <-->|"26.67 MHz DIO + Sync CS"| CONT
    U7 <-->|"SPI2"| SHOT
    U8 <-->|"SPI3"| SHOT

    CONT -->|"atomic release"| SRAM
    SRAM -->|"atomic acquire"| DRAIN --> PSRAM
    SHOT -->|"direct write"| PSRAM

    PSRAM --> HTTP_S --> WIFI
    PSRAM --> HTTP_B --> WIFI
    PSRAM --> USB_B64 --> USB

    WIFI --> SW
    WIFI --> CLI
    USB --> SW
    USB --> CLI
```

---

## 2. Analog Front-End to Physical Units

Both isolated amplifiers feed dual `ADS8681W` 16-bit SAR ADCs configured by default to **`RANGE_SEL_REG = 4` (±2.56 V bipolar differential input, `5.12 V` full-scale span, offset-binary `uint16` with `32768` = 0 V)**.

Firmware stores calibration constants in NVS (`sigcap_cal_t`) and embeds them directly in every 68-byte binary header (`sigcap_bin_header_t`) so raw archives (`.npz`, HTTP streams, USB captures) are **self-describing** and never lose calibration context:

| Parameter | Nominal REV A Value | Meaning |
| --- | --- | --- |
| `range_span_v` | `5.12 V` (`range_reg = 4`) | ADC full-scale input span (±2.56 V) |
| `i_zero_code` / `v_zero_code` | `32768.0` (overridden by NVS zero cal) | Mid-scale zero code |
| `i_v_per_a` | `0.04083333 V/A` | Current channel sensitivity (shunt × AMC3302 gain) |
| `v_v_per_v` | `0.00415800 V/V` (`2 / 481`) | Voltage channel divider × AMC3330 gain |
| `i_polarity` / `v_polarity` | `+1.0` or `-1.0` | Sign convention |

Clients convert raw little-endian `<uint16 current_code, uint16 voltage_code>` pairs to engineering units via:

$$V_{\text{adc}} = \frac{(\text{code} - \text{zero\_code}) \cdot \text{range\_span\_v}}{65536}, \qquad X_{\text{eng}} = \text{polarity} \cdot \frac{V_{\text{adc}}}{\text{v\_per\_unit}}$$

---

## 3. Simultaneous Dual-ADC Hardware Timing (LL-2SDO / DIO)

Both `ADS8681W` ADCs are placed in **2-bit Dual-SDO output mode (`SDO-0` + `SDO-1`, 8 SCLK cycles per 16-bit word)** clocked at **`26.67 MHz`** (`80 MHz APB / 3`) on independent SPI peripherals (`GPSPI2` for Current U7, `GPSPI3` for Voltage U8).

Because both `CONVST/CS` pins reside in GPIO bank 0 (`GPIO17` and `GPIO10`), a single 32-bit write to `GPIO.out_w1tc` / `GPIO.out_w1ts` asserts and releases both chips on the **exact same CPU clock cycle (`0 ns` I–V skew)**:

```mermaid
sequenceDiagram
    participant C1 as Core 1 (ccount loop)
    participant GPIO as GPIO Bank 0 (CS / RVS)
    participant SPI as GPSPI2 (I) & GPSPI3 (V)
    participant ADC as U7 & U8 ADS8681W

    Note over C1: Wait until (int32_t)(next_cyc - ccount) <= 0
    C1->>GPIO: Poll (GPIO.in & rvs_mask) == rvs_mask (conv complete)
    C1->>GPIO: GPIO.out_w1tc = cs_mask (CS LOW, 0 ns I-V skew)
    GPIO->>ADC: Both CONVST/CS fall simultaneously (enter ACQ)
    C1->>SPI: spi_ll_user_start(GPSPI2 & GPSPI3) in parallel
    SPI->>ADC: 8x SCLK @ 26.67 MHz (~300 ns, 2 bits/clk DIO)
    ADC-->>SPI: 16-bit previous conversion word on SDO-0 & SDO-1
    C1->>SPI: Poll spi_ll_usr_is_done(hw_i && hw_v)
    C1->>SPI: Read hw_i->data_buf[0] & hw_v->data_buf[0]
    Note over C1: Enforce minimum tacq >= 350 ns from CS falling edge
    C1->>GPIO: GPIO.out_w1ts = cs_mask (CS HIGH -> launch next SAR conv)
    GPIO->>ADC: Both ADCs sample-and-hold simultaneously (~665 ns tconv)
```

### Per-Sample Timing Budget (`240 MHz` ESP32-S3, `26.67 MHz` SCLK)
- `RVS` ready poll (overlapped with inter-sample wait when `period > t_conv`): `~0–0.67 µs`
- Simultaneous `CS LOW` + parallel 8-clock DIO RX + byte-swap unpack + `t_acq >= 350 ns` + `CS HIGH`: **`~2.2–2.5 µs`**
- Ring push + phase-locked `next_cyc` update: **`~0.3 µs`**
- **Total work per `1×` sample:** `~2.7–3.1 µs` (`320 kSPS` period = `3.125 µs` = `750` cycles exact).

---

## 4. Core-1 Acquisition & Interrupt / Watchdog Safety

### Why `ccount` Polling + Core-1 Interrupt Masking?
1. **Eliminating `gptimer` ISR overhead:** Earlier firmware (`v0.5.1`) triggered each sample from a Level-3 `gptimer` ISR (`~2.5–3.0 µs` entry/exit overhead), capping 0-drop streaming at `80 kSPS`. Moving acquisition into a dedicated `IRAM_ATTR` `ccount` polling loop removed all ISR dispatch latency.
2. **Eliminating 1 kHz Core-1 `SysTick` preemption:** Even in an IRAM polling loop, Core 1's FreeRTOS `SYSTIMER` tick ISR preempted execution for `~6 µs` exactly `1,000×/s`, causing `~1,000 drop_late/s` above `200 kSPS`. Masking low/medium interrupts (`XTOS_SET_INTLEVEL(XCHAL_EXCM_LEVEL)`) during active streaming removes `SysTick` completely and reduces cycle-to-cycle jitter to **`~50–70 ns`**.
3. **Keeping Watchdogs & Flash Sync Safe:**
   - **Level-4 high-priority interrupts** (including `esp_ipc_isr` for cross-core Flash cache locking) stay unmasked above `XCHAL_EXCM_LEVEL`.
   - **Core 0** keeps **`CONFIG_ESP_INT_WDT=y` (800 ms)** and **`CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU0=y` (10 s)** fully active; `CONFIG_ESP_INT_WDT_CHECK_CPU1=n` lets Core 0 feed the interrupt watchdog independently while Core 1 polls.
   - **Core-1 IDLE task** is detached from TWDT (`esp_task_wdt_delete`) on stream start and cleanly re-added (`esp_task_wdt_add`) on stop.
   - **`stop_req`** is checked via relaxed atomic load on every spin iteration, restoring interrupts, TWDT, and SPI buses within `< 10 µs` of disconnect.

```mermaid
flowchart TD
    START["sigcap_stream_start() (under sigcap_state_lock)"] --> C1SETUP["Core 1: Enter LL-2SDO DIO, acquire SPI2/SPI3, prime 2 reads"]
    C1SETUP --> WDT_OFF["Core 1: Detach IDLE1 from TWDT"]
    WDT_OFF --> INT_MASK["Core 1: XTOS_SET_INTLEVEL(XCHAL_EXCM_LEVEL)"]
    INT_MASK --> LOOP{"stop_req == true?"}
    LOOP -- No --> WAIT["Spin on ccount until next_cyc"]
    WAIT --> LATE{"now - next_cyc >= period_cyc?"}
    LATE -- Yes --> DROP["Increment drop_late & advance next_cyc"]
    LATE -- No --> ACQ["Acquire OSR sub-samples & rounded average"]
    DROP --> ACQ
    ACQ --> PUSH["Push (I, V) to Stage-1 Internal SRAM ring"]
    PUSH --> LOOP
    LOOP -- Yes --> INT_RESTORE["Core 1: XTOS_RESTORE_INTLEVEL(prev)"]
    INT_RESTORE --> WDT_ON["Core 1: Re-attach IDLE1 to TWDT & release SPI"]
    WDT_ON --> STATS["Publish stream_stats & release sigcap_state_lock"]
```

---

## 5. Buffering, Locking & Drop Accounting

### Concurrency & Shared PSRAM Buffer
- **`sigcap_state_lock(timeout_ms)`** serializes all ADC and PSRAM capture operations across both the HTTP server and the USB CLI. If a stream is active, competing HTTP capture requests return **`409 Conflict` (`ADC busy`)**.
- **`1 MiB` PSRAM buffer (`262,144` pairs)** is allocated once at boot and reused cleanly as either:
  - the **Stage-2 SPSC ring** during `/api/stream/continuous` (`819 ms` of Wi-Fi airtime cushion at `320 kSPS`), or
  - the **contiguous capture store** during single-shot HTTP or USB captures.

### Phase-Locked Drop Tracking (`GET /api/status` → `stream_stats`)
Core 1 advances a phase-locked accumulator (`next_cyc += period_cyc`) so long captures stay locked to the 240 MHz XTAL PLL without cumulative drift. `drop_late` increments only when `(now - next_cyc) >= period_cyc`:

| Field | Meaning |
| --- | --- |
| `drop_late` | Core 1 fell `>= 1` full sample period behind schedule |
| `drop_rvs` | ADC `RVS` did not assert within `10 µs` |
| `drop_sram` | Stage-1 64 KiB Internal-SRAM ring full (Core-0 drainer stalled `> 51 ms` @ `320 kSPS`) |
| `drop_psram` | Stage-2 1 MiB PSRAM ring full (Wi-Fi/TCP client stalled `> 819 ms` @ `320 kSPS`) |
| `max_isr_ns` / `max_dt_ns` | Peak sample work time (including OSR) / peak sample-to-sample interval |
| `sram_peak` / `psram_peak` | Peak occupancy (pairs) of Stage-1 (`16,384`) and Stage-2 (`262,144`) rings |

---

## 6. Transport & Wire Formats (Network vs. USB)

All three waveform transports share the exact same **68-byte little-endian `sigcap_bin_header_t` (`"SGCP"`)** and **4-byte `<uint16 i_code, uint16 v_code>`** sample representation:

```mermaid
flowchart TD
    subgraph T1["Path A: Wi-Fi Continuous Stream (GET /api/stream/continuous)"]
        A1["HTTP 200 · application/octet-stream · X-SigCap-OSR: N"]
        A2["Prologue: 68 B sigcap_bin_header_t (format_version=2, header_crc32)"]
        A3["Chunk 1..K: 16 B sigcap_stream_chunk_hdr_t ('SCHK', seq, count, dropped, achieved_hz) + 4*count B pairs"]
        A1 --> A2 --> A3
    end

    subgraph T2["Path B: Wi-Fi Single-Shot (GET /api/capture/binary or /api/capture/stream)"]
        B1["HTTP 200 · application/octet-stream · X-SigCap-Payload-CRC32"]
        B2["68 B sigcap_bin_header_t (format_version=1, payload_crc32 + header_crc32)"]
        B3["Contiguous 4*N B payload (64..262,144 pairs)"]
        B1 --> B2 --> B3
    end

    subgraph T3["Path C: USB-C WebSerial (api capture -n N -r Hz -f b64)"]
        C1["BEGIN_SIGCAP_B64"]
        C2["HDR:<base64 of 68 B sigcap_bin_header_t w/ header & payload CRC-32>"]
        C3["D:<64 Base64 chars = 48 B = 12 pairs> (repeats, yields every 64 lines)"]
        C4["END_SIGCAP_B64"]
        C1 --> C2 --> C3 --> C4
    end
```

### Transport Comparison

| Aspect | Wi-Fi Continuous (`/api/stream/continuous`) | Wi-Fi Single-Shot (`/api/capture/stream` or `/binary`) | USB-C WebSerial (`api capture -f b64`) |
| --- | --- | --- | --- |
| **Max Duration / Size** | **Unbounded** (RAM/disk limited on host) | Up to `262,144` pairs (`1 MiB` PSRAM) | Up to `262,144` pairs (`1 MiB` PSRAM) |
| **Sustained Gapless Rate** | **Up to `320 kSPS/ch` (`10.24 Mbps`, 0 drops)** | Burst into PSRAM, then HTTP download | Burst into PSRAM, then Base64 text download |
| **Integrity Checks** | `header_crc32`, chunk magic `"SCHK"`, monotonic `seq`, per-chunk `dropped` | `header_crc32` + full `payload_crc32` (IEEE 802.3) | `header_crc32` + full `payload_crc32` (IEEE 802.3) |
| **Framing Overhead** | `16 B` per `chunk` (`64..8192` pairs, `< 0.05%` at `8192`) | `68 B` total | `~38%` (Base64 + `D:\n` line framing) |
| **Primary Role** | Real-time scope/recorder, NILM datasets, headless `sigcap record` & `monitor` | Short snapshots, single-RTT captures, CSV downloads | Zero-network provisioning (`api wifi b64`), diagnostics, bench burst capture |

> **USB vs. Wi-Fi Note:** Native USB Serial/JTAG shares the console stream with text diagnostics and uses line-framed Base64 (`48 B` = 12 pairs per `D:` line, yielding 1 tick every 64 lines to keep USB CDC buffers drained without blocking). Because of that text-framing overhead and the absence of a dedicated bulk USB endpoint, **Wi-Fi HTTP (`/api/stream/continuous`) is the high-throughput gapless streaming path**, while USB-C is designed for reliable provisioning, firmware flashing, diagnostics, and CRC-verified burst captures up to `262,144` pairs.

---

## 7. Automatic Hardware Oversampling (OSR)

When `osr=0` (auto), Core 1 computes the maximum zero-drop boxcar oversampling factor `max_osr` (`1..64`) fitting inside `period - margin` at `~2.5 µs` per sub-sample (`margin = clamp(period / 12, 2.0 µs, 20.0 µs)`):

- Sub-samples are **uniformly distributed across `(period - margin)`** (`sub_period_cycles = span / (osr - 1)`), forming an evenly spaced $\mathrm{sinc}$ anti-aliasing filter rather than a tight burst.
- Rounded division `(sum + (osr >> 1)) / osr` prevents `-0.5 LSB` truncation bias.

---

## 8. Measured Performance & Unloaded Noise Floor (REV A)

Measured live over Wi-Fi (`10.0.3.187`, `241.8 Vrms` mains connected, load removed for noise floor):

| Output Rate | CPU Cycles / Sample | Auto OSR | Sustained 0-Drop Verified | Peak `max_dt` (Jitter) | Unloaded Raw `I_ac_rms` | Soft-Filtered `I_ac_rms` (`10 kHz` LPF + notches) | Notes |
| --- | --- | --- | --- | --- | --- | --- | --- |
| **5 kSPS** | `48,000` | **`64×`** | 0 drops | `200.05 µs` | **6.68 mA** | **6.68 mA** | Lowest noise floor |
| **10 kSPS** | `24,000` | **`36×`** | 0 drops | `100.05 µs` (~50 ns) | **8.64 mA** | **8.64 mA** | Clean harmonic analysis |
| **20 kSPS** | `12,000` | **`18×`** | 0 drops | — | **12.86 mA** | **12.86 mA** | — |
| **40 kSPS** | `6,000` | **`9×`** | 0 drops | — | **18.21 mA** | **11.23 mA** | — |
| **50 kSPS** | `4,800` | **`7×`** | 0 drops | — | **21.16 mA** | **10.80 mA** | — |
| **80 kSPS** | `3,000` | **`4×`** *(was 2×)* | 0 drops | `12.57 µs` (~70 ns) | **30.28 mA** *(was 58.9)* | **13.81 mA** *(was 25.8)* | Balanced NILM default (~2× quieter vs v0.5.1) |
| **100 kSPS** | `2,400` | **`3×`** *(was 1×)* | 0 drops | `10.07 µs` (~70 ns) | **29.63 mA** | **11.03 mA** | Very low filtered noise |
| **120 kSPS** | `2,000` | **`2×`** | 0 drops | `8.40 µs` (~70 ns) | **51.45 mA** | **12.26 mA** | — |
| **160 kSPS** | `1,500` | `1×` | 0 drops | `6.32 µs` (~70 ns) | 68.07 mA | 26.23 mA | `629.3 kHz` aliases to `10.7 kHz` |
| **200 kSPS** | `1,200` | `1×` | 0 drops | `5.07 µs` (~70 ns) | 68.00 mA | **13.18 mA** | `629.3 kHz` aliases to `29.3 kHz` |
| **250 kSPS** | `960` | `1×` | 15 s soak (3.74M pts, **0 drops**) | `4.07 µs` (~70 ns) | 67.96 mA | **12.15 mA** | **Cleanest wideband (`0–120 kHz` spur-free)** |
| **300 kSPS** | `800` | `1×` | 30 s soak (8.99M pts, **0 drops**) | `3.67 µs` | 67.98 mA | **~13 mA** | `150 kHz` Nyquist (`629.3 kHz` @ `29.3 kHz`) |
| **320 kSPS** | `750` | `1×` | 30 s soak (9.59M pts, **0 drops**) | `3.35 µs` | 67.98 mA | 24.55 mA | **Max gapless (10.24 Mbps, `160 kHz` BW)** |

*(At `320 kSPS` over a 30-second soak, `sram_peak = 2,012 / 16,384` (12.3%) and `psram_peak = 14,956 / 262,144` (5.7%).)*

---

## 9. REV A Front-End Aliasing Note (`~629.3 kHz` Carrier)

Multi-rate unloaded spectral measurements on REV A identified a narrowband carrier at **`~629.3 kHz`** (from the AMC3302 isolated DC-DC / modulator circuitry) passing through the wideband REV A input network and aliasing according to $f_{\text{alias}} = \min(f_c \bmod f_s,\; f_s - (f_c \bmod f_s))$:

- At **`160` / `320 kSPS`** (`1×` OSR): folds to **`~10.7 kHz`** (on the skirt of a `10 kHz` LPF → `~25 mA` filtered).
- At **`200` / `300 kSPS`**: folds to **`~29.3 kHz`** (attenuated by the `10 kHz` LPF to `~12–13 mA`).
- At **`250 kSPS`**: folds to **`~120.7 kHz`** (parked at the top of the `125 kHz` Nyquist band, leaving **`0–120 kHz` spur-free**).
- At **`80 kSPS` (`4×` OSR)** and **`100 kSPS` (`3×` OSR)**: evenly-spaced hardware OSR sinc nulls cut the aliased carrier by `~6 dB` before decimation.

For **REV B hardware**, adding an analog anti-aliasing RC pole around `~100–150 kHz` ahead of the ADS8681W inputs is recommended to attenuate the `629.3 kHz` carrier prior to sampling.
