#!/usr/bin/env python3
"""
SigCap REV A host utility (communicates exclusively over native USB Serial/JTAG).

Examples:
  python3 tools/sigcap_host.py --cmd info
  python3 tools/sigcap_host.py --cmd selftest
  python3 tools/sigcap_host.py --capture-b64 out.csv --count 4096 --rate 10000 --mode dio
"""

import argparse
import base64
import csv
import glob
import struct
import sys
import time
import zlib

import serial

BIN_MAGIC = 0x50434753  # "SGCP"
HDR_FMT = "<IHHIIIIiHHBBHffffffII"
HDR_SIZE = struct.calcsize(HDR_FMT)
assert HDR_SIZE == 68


def auto_detect_port() -> str:
    matches = sorted(glob.glob("/dev/serial/by-id/*Espressif*USB*JTAG*"))
    if matches:
        return matches[0]
    acm = sorted(glob.glob("/dev/ttyACM*"))
    if acm:
        return acm[0]
    raise RuntimeError("No Espressif USB Serial/JTAG device found (/dev/ttyACM*)")


def open_usb_serial(port: str) -> serial.Serial:
    """Open Espressif USB Serial/JTAG without toggling DTR/RTS reset lines."""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def sync_prompt(ser: serial.Serial, timeout_s: float = 6.0) -> None:
    deadline = time.monotonic() + timeout_s
    buf = bytearray()
    while time.monotonic() < deadline:
        ser.write(b"\r\n")
        ser.flush()
        t_wait = time.monotonic() + 0.4
        while time.monotonic() < t_wait:
            chunk = ser.read(ser.in_waiting or 1)
            if chunk:
                buf.extend(chunk)
        if buf.rstrip(b" \r\n").endswith(b"sigcap>"):
            # Drain any straggler bytes
            time.sleep(0.1)
            ser.read(ser.in_waiting or 0)
            return
    raise RuntimeError(f"Timed out waiting for 'sigcap> ' prompt (got {len(buf)} bytes)")


def send_command(ser: serial.Serial, cmd: str, timeout_s: float = 15.0) -> str:
    ser.reset_input_buffer()
    ser.write((cmd.strip() + "\r\n").encode("utf-8"))
    ser.flush()

    buf = bytearray()
    deadline = time.monotonic() + timeout_s
    while time.monotonic() < deadline:
        chunk = ser.read(ser.in_waiting or 1)
        if chunk:
            buf.extend(chunk)
            if buf.rstrip(b" \r\n").endswith(b"sigcap>"):
                break
    text = buf.decode("utf-8", errors="replace").replace("\r\n", "\n")
    # Strip echoed command and trailing prompt
    lines = text.splitlines()
    while lines and (lines[0].strip() == "" or lines[0].strip().endswith(cmd.strip())):
        lines = lines[1:]
    while lines and (lines[-1].strip() == "" or lines[-1].strip() == "sigcap>"):
        lines = lines[:-1]
    return "\n".join(lines)


def decode_b64_capture(text: str):
    lines = [ln.strip() for ln in text.splitlines()]
    try:
        start = lines.index("BEGIN_SIGCAP_B64")
        end = lines.index("END_SIGCAP_B64", start + 1)
    except ValueError as exc:
        raise RuntimeError("Missing BEGIN_SIGCAP_B64 / END_SIGCAP_B64 markers") from exc

    body = lines[start + 1 : end]
    if not body or not body[0].startswith("HDR:"):
        raise RuntimeError("Missing HDR: line in base64 capture")

    hdr_bytes = base64.b64decode(body[0][4:])
    if len(hdr_bytes) != HDR_SIZE:
        raise RuntimeError(f"Header size mismatch: got {len(hdr_bytes)}, expected {HDR_SIZE}")

    fields = struct.unpack(HDR_FMT, hdr_bytes)
    (
        magic, header_bytes, fmt_ver, sample_count,
        req_hz, ach_hz, dropped, iv_skew_ns,
        i_range, v_range, cap_mode, flags, cal_ver,
        i_zero, i_v_per_a, i_pol,
        v_zero, v_v_per_v, v_pol,
        payload_crc, header_crc,
    ) = fields

    if magic != BIN_MAGIC:
        raise RuntimeError(f"Bad magic: 0x{magic:08X}")

    calc_hcrc = zlib.crc32(hdr_bytes[:-4]) & 0xFFFFFFFF
    if calc_hcrc != header_crc:
        raise RuntimeError(f"Header CRC mismatch: calc=0x{calc_hcrc:08X} rx=0x{header_crc:08X}")

    payload = b"".join(
        base64.b64decode(ln[2:], validate=True)
        for ln in body[1:]
        if ln.startswith("D:")
    )
    expected_bytes = sample_count * 4
    if len(payload) != expected_bytes:
        raise RuntimeError(f"Payload size mismatch: got {len(payload)}, expected {expected_bytes}")

    calc_pcrc = zlib.crc32(payload) & 0xFFFFFFFF
    if calc_pcrc != payload_crc:
        raise RuntimeError(f"Payload CRC mismatch: calc=0x{calc_pcrc:08X} rx=0x{payload_crc:08X}")

    pairs = list(struct.iter_unpack("<HH", payload))
    meta = {
        "format_version": fmt_ver,
        "sample_count": sample_count,
        "requested_rate_hz": req_hz,
        "achieved_rate_hz": ach_hz,
        "dropped_samples": dropped,
        "iv_skew_ns": iv_skew_ns,
        "i_range_reg": i_range,
        "v_range_reg": v_range,
        "capture_mode": cap_mode,
        "cal_valid": bool(flags & 1),
        "cal_version": cal_ver,
        "i_zero_code": i_zero,
        "i_v_per_a": i_v_per_a,
        "i_polarity": i_pol,
        "v_zero_code": v_zero,
        "v_v_per_v": v_v_per_v,
        "v_polarity": v_pol,
        "payload_crc32": f"0x{payload_crc:08X}",
    }
    return meta, pairs


def range_span_v(range_reg: int, vref: float = 4.096) -> float:
    table = {
        0: 6.0, 1: 5.0, 2: 3.0, 3: 2.5, 4: 1.25,
        8: 3.0, 9: 2.5, 10: 1.5, 11: 1.25,
    }
    return table.get(range_reg & 0xF, 1.25) * vref


def main() -> int:
    ap = argparse.ArgumentParser(description="SigCap REV A USB host utility")
    ap.add_argument("-p", "--port", default=None, help="Serial device (default: auto-detect Espressif USB JTAG)")
    ap.add_argument("-t", "--timeout", type=float, default=30.0, help="Command timeout in seconds")
    ap.add_argument("--cmd", action="append", help="Console command to execute (repeatable)")
    ap.add_argument("--capture-b64", metavar="OUT_CSV", help="Run binary base64 capture, verify CRC32, and save CSV")
    ap.add_argument("-n", "--count", type=int, default=4096, help="Sample pairs for --capture-b64")
    ap.add_argument("-r", "--rate", type=int, default=1000, help="Sample rate Hz for --capture-b64")
    ap.add_argument("-m", "--mode", default="bb", choices=["bb", "spi1", "dio", "ll"], help="Capture mode")
    ap.add_argument("-s", "--sclk-mhz", type=float, default=20.0, help="SPI SCLK MHz for SPI/DIO modes")
    args = ap.parse_args()

    port = args.port or auto_detect_port()
    print(f"Using USB Serial/JTAG port: {port}", file=sys.stderr)

    with open_usb_serial(port) as ser:
        sync_prompt(ser, timeout_s=6.0)
        if args.cmd:
            for c in args.cmd:
                print(f">>> {c}")
                out = send_command(ser, c, timeout_s=args.timeout)
                print(out)

        if args.capture_b64:
            cmd = f"capture -n {args.count} -r {args.rate} -m {args.mode} -s {args.sclk_mhz} -f b64"
            print(f">>> {cmd}", file=sys.stderr)
            out = send_command(ser, cmd, timeout_s=max(args.timeout, 60.0))
            meta, pairs = decode_b64_capture(out)
            print("CRC32 verified OK! Metadata:", meta, file=sys.stderr)

            i_span = range_span_v(meta["i_range_reg"])
            v_span = range_span_v(meta["v_range_reg"])
            with open(args.capture_b64, "w", newline="") as f:
                w = csv.writer(f)
                w.writerow(["index", "i_code", "v_code", "i_amps", "v_volts"])
                for idx, (ic, vc) in enumerate(pairs):
                    ia = meta["i_polarity"] * (((ic - meta["i_zero_code"]) * i_span / 65536.0) / meta["i_v_per_a"])
                    vv = meta["v_polarity"] * (((vc - meta["v_zero_code"]) * v_span / 65536.0) / meta["v_v_per_v"])
                    w.writerow([idx, ic, vc, f"{ia:.6f}", f"{vv:.4f}"])
            print(f"Saved {len(pairs)} verified pairs to {args.capture_b64}", file=sys.stderr)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
