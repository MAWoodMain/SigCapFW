# SigCap REV A — ESP-IDF Firmware

ESP-IDF bring-up, hardware verification, and dual-ADC acquisition firmware for **SigCap REV A** ([MAWoodMain/SigCapHW](https://github.com/MAWoodMain/SigCapHW)).

All flashing, console interaction, diagnostics, and waveform exports run over **native USB Serial/JTAG** (USB-C J4, GPIO19/20) — **no UART0 (J5) adapter is required**. Optional on-demand Wi-Fi commands (`wifi scan`, `wifi ap`, `wifi sta`) are included while keeping radio disabled at boot for clean ADC timing.

## Toolchain & SDK

- **ESP-IDF version**: `v5.5.6` (installed at `/home/matt/esp/esp-idf`)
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

Board signals: `GPIO1` = TPS2116 power mux `ST` (`0` = USB, `1` = IRM-05-5), `GPIO0` = `BOOT` button (`SW2`), `GPIO19/20` = Native USB D−/D+, `GPIO26` = reserved for module PSRAM.

> **Safety**: Test initial firmware on USB power with mains disconnected. Both ADC `RST` pins are pulled high with no ESP GPIO connection — software reset or flashing does not reset the ADCs, so firmware explicitly rewrites and verifies ADC configuration on every boot.

## Build, Flash, and Monitor (USB-only)

```bash
. /home/matt/esp/esp-idf/export.sh
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

If automatic USB bootloader entry fails, hold **SW2 (BOOT)**, tap **SW1 (RST)**, release **BOOT**, run `idf.py -p /dev/ttyACM0 flash`, then tap **SW1 (RST)**.

## Host Unit Tests

Pure-C ADS8681W command packing, dual-SDO unpacking, even-parity verification, unit scaling, and CRC-32 framing tests run natively on Linux:

```bash
make -C test_host
```

## Interactive USB Console Commands (`sigcap>`)

| Command | Description |
| --- | --- |
| `info` | Chip rev, 4 MB flash, 2 MB Quad PSRAM, heap, GPIO1 power mux, die temp, calibration |
| `memtest [kib]` | Pattern, walking-bit, and address-hash PSRAM test + write/read MB/s |
| `selftest` | Full automated REV A hardware bring-up suite (T1–T11) |
| `adc init` | Re-apply & verify Mode 0, single-SDO, ±2.56 V internal ref on U7 & U8 |
| `adc pins` | Snapshot live RVS / SDO-0 / SDO-1 levels |
| `adc regs [i\|v\|both]` | Dump all ADS8681W registers & decoded AVDD/input alarm flags |
| `adc read [count]` | Read immediate raw codes, ADC mV, engineering units, and `t_conv` |
| `adc range <i\|v\|both> <0..11>` | Switch `RANGE_SEL_REG` (default `4` = ±2.56 V) |
| `adc testpat [i\|v\|both]` | Verify 1-SDO, parity, 2-SDO bit-bang, SPI 1-SDO, and 20 MHz SPI DIO test patterns |
| `capture [-n N] [-r Hz] [-m bb\|spi1\|dio\|ll] [-s MHz] [-f summary\|csv\|b64]` | Finite two-channel capture with statistics, CSV, or CRC-32 base64 binary export |
| `bench` | Throughput & skew ladder (1 kSPS bit-bang up to max dual-SDO LL) |
| `cal show\|zero\|scale\|reset` | Persistent NVS per-channel zero & span calibration |
| `wifi scan\|ap\|sta\|off` | On-demand Wi-Fi RF scan or SoftAP/STA HTTP endpoints (`/status`, `/capture`) |
| `reboot` | Soft-reboot ESP32-S3 (verifies USB recovery & ADC reconfiguration) |

## Host Script

```bash
/home/matt/.espressif/python_env/idf5.5_py3.14_env/bin/python tools/sigcap_host.py --cmd selftest
/home/matt/.espressif/python_env/idf5.5_py3.14_env/bin/python tools/sigcap_host.py --capture-b64 idle.csv -n 4096 -r 10000 -m dio
```
