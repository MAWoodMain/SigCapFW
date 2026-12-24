# Update SigCap REV A from Home Assistant

Use [SigCapHA 0.4.0 or later](https://github.com/MAWoodMain/SigCapHA/blob/main/FIRMWARE.md) and the 4 MiB ESP32-S3 REV A board. Network updates are off until you pair. Home Assistant fetches stable GitHub releases. The instrument only needs LAN access.

## First installation or recovery over USB

1. Finish any recording, disarm capture, disconnect mains and isolate the unit before connecting USB-C J4. Check the board identity and flash size. Record the settings and back up flash in a private location. For example, with esptool 5, use `esptool --chip esp32s3 --port PORT read-flash 0 0x400000 backup.bin`. Substitute the actual port. Protect this file like a password.
2. The original 0.7.x bootloader and partition table cannot do a network upgrade. Use the [USB flasher](https://mawoodmain.github.io/SigCapFW/) for 0.8.1 or later. Leave **Erase device** unchecked. Alternatively download the four separate files from one [release](https://github.com/MAWoodMain/SigCapFW/releases), verify them against its SHA256SUMS.txt and run

   ```sh
   esptool --chip esp32s3 --port PORT write-flash 0x0 bootloader.bin 0x8000 partition-table.bin 0x10000 sigcap.bin 0x3fe000 ota_data_initial.bin
   ```

   This resets boot selection to the first slot, including after a successful update to the second slot. It preserves NVS at 0x9000 and storage at 0x210000. **The merged factory image overwrites settings.** Never send a bootloader, partition table or factory image to the network endpoint.
3. Check `api status` over USB. Verify version, station connection, calibration and telemetry. With the unit idle and Wi-Fi connected, turn off terminal logging and enter `api ota pair`. Save the 64 hexadecimal characters in the matching SigCap integration options over a trusted HA connection. Pairing again rotates the key. `api ota disable` revokes it. Forgetting it in HA only removes HA's copy.
4. Open **Settings → System → Updates** in HA when a newer stable release is available. Disarm before installing. Leave power and Wi-Fi connected. After reboot verify firmware, telemetry and capture settings before rearming. A restart resets volatile counters and interrupts monitoring.

If the trial cannot reconnect and be confirmed within 150 seconds of application startup, it restarts. The [ESP-IDF rollback bootloader](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/system/ota.html) discards an unconfirmed trial on reset. Wait for the old version, then refresh the HA entity. If neither version returns, check power and Wi-Fi and use USB recovery. A boot hang before application startup may need a reset. Restore a full backup only to its original board.

## Protocol for controllers

Use one controller per instrument. HMAC-SHA256 authenticates status, image authorization and confirmation with the decoded 32-byte secret. All hex strings are lowercase. Messages use ASCII with no trailing newline. HTTP provides no confidentiality. Keep the board on a trusted, restricted LAN. Other capture and configuration endpoints remain unauthenticated. Anyone with the key can authorize code. This design trusts HA and GitHub release integrity and does not implement secure boot or independent publisher signatures.

- GET `/api/ota` with `X-SigCap-Client` set to 16 fresh random bytes encoded as hex. Verify `X-SigCap-Proof` against HMAC of `status:<client>:` followed by the exact response bytes. Check station MAC (12 hex digits), version, active slot, application ELF SHA-256 (`image`) and `pending`. Each status request replaces the single-use 60-second `challenge`.
- POST `/api/ota` with raw `sigcap.bin`, explicit decimal Content-Length, `X-SigCap-SHA256` (file digest) and `X-SigCap-Auth` (HMAC of `upload:<challenge>:<length>:<digest>`). The inactive slot is 0x1d0000 bytes. Only a valid newer stable sigcap application can be selected. HTTP 202 means restart requested. On disconnect inspect boot state before retrying.
- Poll authenticated status. Require the same instrument, opposite slot, expected version and ELF digest from the verified image. Only then POST an empty body to `/api/ota/confirm` with `X-SigCap-Auth` set to the HMAC of `confirm:<challenge>:0:<image>`. Verify HTTP 200 and a fresh authenticated status with `pending` false. Never confirm an unknown trial.
