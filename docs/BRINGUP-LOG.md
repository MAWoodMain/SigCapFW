# SigCap REV A — Hardware Bring-Up Log

## 2026-12-10 — Initial Firmware & Host Verification (Pre-Flash)

- **Firmware repo**: local git repository in `/home/matt/code/SigCap`
- **ESP-IDF version**: `v5.5.6` (`/home/matt/esp/esp-idf`)
- **Hardware design reference**: `MAWoodMain/SigCapHW` REV A (`ESP32-S3-MINI-1-N4R2`, U7 Current `ADS8681WRUMR`, U8 Voltage `ADS8681WRUMR`)
- **Status**: Firmware built cleanly for `esp32s3` and host protocol unit tests passed; paused prior to flashing `/dev/ttyACM0` while hardware is in use by another agent.

## Live Hardware Bring-Up Observations

*(To be populated once `/dev/ttyACM0` is available and `selftest` / `wifi scan` / `reboot` are executed on prototype hardware.)*
