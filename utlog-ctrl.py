#!/usr/bin/env python3
"""utlog-ctrl.py - host control tool for the CH32V003 utlog firmware.

Standard library only (serial port via pyserial is NOT stdlib, so this
tool talks to the firmware through a /dev/ttyUSB* device using plain
os.open/read/write, 8N1 at 115200 - the firmware has a fixed baud rate).

Protocol, all multi-byte values MSB-first hex:
  host holds the WAKEUP pin (PC1) low while connected.
  'T' -> 16 hex epoch + 2 hex interval(min) + 8 hex soft-reset counter
         + 4 hex count + 2 hex per sample (signed char, half-degrees C)
         + CRLF
  'R' -> erase log, "OK" + CRLF
  'S' + 16 hex epoch (MSB first) -> "OK" + CRLF
  'I' + 2 hex minutes (1..60)    -> "OK" + CRLF
  'M' -> 2 hex chars = signed char, half-degrees C (same representation
         as the 'T' samples) + CRLF; printed here as decimal degC
  'B' -> "OK" + CRLF, then the MCU system-resets; the ~3 s boot blink
         after reset keeps the programming pin undriven (programming
         window for reflashing)
  'c' -> "b" + CRLF, then the MCU sleeps 60 s (nominal; 125 AWU counts)
         in standby ignoring the WAKEUP pin, then "e" + CRLF; the host
         measures the real time between 'b' and 'e' to get the true LSI
  'C' + 6 hex LSI-in-Hz (MSB first) -> "OK" + CRLF; stored in the AUX page
         and used for the AWU sleep windows

Usage:
  utlog-ctrl.py [--port /dev/ttyUSB0] [--reset] [--set-time] [--fetch OUT.csv]
                [--interpolate-time] [--measure] [--reboot] [--interval MIN]
                [--calibrate-clock] [--name NAME] [--firmware-revision]
"""

import argparse
import os
import struct
import sys
import time
import datetime

BAUD = 115200  # fixed in firmware (48 MHz / UART_BRR)


def open_port(path):
    # Raw 8N1, no flow control. pyserial would be nicer but is not stdlib;
    # termios is stdlib on Linux/macOS.
    import termios
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    attrs = termios.tcgetattr(fd)
    # iflag: no input processing; oflag: no output processing; lflag: raw
    attrs[0] = 0
    attrs[1] = 0
    attrs[3] = 0
    # cflag: 8N1, enable receiver, ignore modem lines, raw speed via cfsetispeed
    attrs[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[4] = BAUD  # ispeed
    attrs[5] = BAUD  # ospeed (B115200 constant works as index on Linux)
    termios.tcsetattr(fd, termios.TCSANOW, attrs)
    return fd


def read_byte(fd, timeout=2.0):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            b = os.read(fd, 1)
            if b:
                return b[0]
        except BlockingIOError:
            time.sleep(0.005)
    return None


def read_line(fd, timeout=5.0):
    """Read until CRLF; returns the line without CRLF, or None on timeout."""
    buf = bytearray()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        try:
            b = os.read(fd, 64)
            if b:
                buf += b
                if buf.endswith(b"\r\n"):
                    return bytes(buf[:-2])
        except BlockingIOError:
            time.sleep(0.005)
    return bytes(buf) if buf else None


def send(fd, data: bytes):
    os.write(fd, data)


def cmd_simple(fd, c: str, expect_ok=True):
    send(fd, c.encode())
    line = read_line(fd)
    if line is None:
        raise RuntimeError(f"no reply to {c!r}")
    if expect_ok and line != b"OK":
        raise RuntimeError(f"reply to {c!r}: {line!r} (expected OK)")
    return line


def cmd_fetch(fd):
    """Send 'T', parse the log dump.
    Returns (epoch, interval_min, softreset_counter, name_bytes, samples)."""
    send(fd, b"T")
    line = read_line(fd, timeout=30.0)
    if line is None or len(line) < 30 + 64:
        raise RuntimeError(f"bad 'T' reply: {line!r}")
    s = line.decode("ascii")
    epoch = int(s[0:16], 16)
    interval = int(s[16:18], 16)
    softreset = int(s[18:26], 16)
    count = int(s[26:30], 16)
    name_hex = s[30:30 + 64]
    hex_samples = s[30 + 64:]
    if len(hex_samples) != 2 * count:
        raise RuntimeError(f"count {count} but {len(hex_samples)//2} sample bytes")
    name_bytes = bytes.fromhex(name_hex)
    samples = [struct.unpack(">b", bytes.fromhex(hex_samples[2*i:2*i+2]))[0]
               for i in range(count)]  # signed char, half-degrees C
    return epoch, interval, softreset, name_bytes, samples


CAL_AWU_COUNTS = 125  # 'c' sleeps this many AWU counts = 60 s at nominal 128 kHz


def cmd_calibrate_clock(fd):
    """'c': MCU replies 'b', sleeps 60 s (nominal) in standby ignoring
    WAKEUP, then replies 'e'. The real elapsed time T between 'b' and 'e'
    gives the true LSI frequency: f = CAL_AWU_COUNTS * 61440 / T.
    Sends the result back with 'C' (6 hex chars, MSB first)."""
    send(fd, b"c")
    line = read_line(fd, timeout=5.0)
    if line != b"b":
        raise RuntimeError(f"bad 'c' reply: {line!r} (expected 'b')")
    t0 = time.monotonic()  # capture before printing, so the print is not timed
    print("MCU acknowledged ('b') - now sleeping ~60 s in standby "
          "(calibration in progress, ignoring WAKEUP); waiting for 'e'...")
    line = read_line(fd, timeout=120.0)  # the calibration sleep itself
    t1 = time.monotonic()
    if line != b"e":
        raise RuntimeError(f"bad post-sleep reply: {line!r} (expected 'e')")
    elapsed = t1 - t0
    lsi_hz = CAL_AWU_COUNTS * 61440 / elapsed
    print(f"MCU slept {elapsed:.3f} s for 60 s nominal -> "
          f"LSI = {lsi_hz:.0f} Hz (bias vs 128 kHz nominal: {lsi_hz/128000 - 1:+.1%})")
    cmd_simple(fd, "C" + f"{int(round(lsi_hz)):06X}")
    print(f"calibrated LSI {int(round(lsi_hz))} Hz stored in AUX (OK)")


def validate_name(name_bytes: bytes) -> str:
    """Decode the 32-byte node name as UTF-8; invalid bytes -> '_'.
    Trailing NUL padding is stripped."""
    text = name_bytes.rstrip(b"\0").decode("utf-8", errors="replace")
    return "".join(ch if ch != "�" else "_" for ch in text)


def main():
    ap = argparse.ArgumentParser(description="utlog host control tool")
    ap.add_argument("--port", default="/dev/ttyUSB0", help="serial port (default /dev/ttyUSB0)")
    ap.add_argument("--reset", action="store_true", help="send 'R' (erase log)")
    ap.add_argument("--set-time", action="store_true",
                    help="send 'S' with current UTC UNIX epoch")
    ap.add_argument("--fetch", metavar="OUT.csv",
                    help="send 'T' and save samples to CSV (timestamp,temp_C)")
    ap.add_argument("--interpolate-time", action="store_true",
                    help="with --fetch: take the first sample's on-device time and the last "
                         "sample's current host time as ground truth, linearly interpolate "
                         "the times in between, and add them as a timestamp_interp CSV column")
    ap.add_argument("--measure", action="store_true", help="send 'M', print temperature")
    ap.add_argument("--reboot", action="store_true",
                    help="send 'B': reboot the MCU (opens the ~3 s programming window after reset)")
    ap.add_argument("--interval", type=int, metavar="MIN",
                    help="send 'I' with interval in minutes (1..60)")
    ap.add_argument("--firmware-revision", action="store_true",
                    help="send 'V', print firmware revision string")
    ap.add_argument("--name", metavar="NAME",
                    help="send 'N' with the node name (padded/truncated to 32 bytes, sent as 64 hex chars)")
    ap.add_argument("--calibrate-clock", action="store_true",
                    help="send 'c': MCU sleeps 60 s in standby, host times it and stores the measured LSI in AUX via 'C'")
    args = ap.parse_args()

    if args.interpolate_time and not args.fetch:
        ap.error("--interpolate-time only makes sense together with --fetch OUT.csv")
    if not any([args.reset, args.set_time, args.fetch, args.measure,
                args.reboot, args.interval, args.firmware_revision, args.name,
                args.calibrate_clock]):
        ap.error("nothing to do: pass --reset/--set-time/--fetch/--measure/--reboot/--interval/--firmware-revision/--name/--calibrate-clock")

    fd = open_port(args.port)
    try:
        if args.reset:
            cmd_simple(fd, "R")
            print("log erased (OK)")

        if args.set_time:
            now = int(time.time())
            cmd_simple(fd, "S" + f"{now:016X}")
            print(f"time set to {now} "
                  f"({datetime.datetime.fromtimestamp(now, datetime.timezone.utc)} UTC, "
                  f"{datetime.datetime.fromtimestamp(now)} local)")

        if args.interval is not None:
            if not 1 <= args.interval <= 60:
                ap.error("interval must be 1..60 minutes")
            cmd_simple(fd, "I" + f"{args.interval:02X}")
            print(f"interval set to {args.interval} min (OK)")

        if args.measure:
            send(fd, b"M")
            line = read_line(fd)
            if line is None or len(line) != 2:
                raise RuntimeError(f"bad 'M' reply: {line!r}")
            # 2 hex chars = signed char in half-degrees C (same encoding
            # as the 'T' samples); convert to decimal degrees C here.
            half = struct.unpack(">b", bytes.fromhex(line.decode("ascii")))[0]
            print(f"temperature: {half / 2:.1f} C")

        if args.reboot:
            cmd_simple(fd, "B")
            print("reboot requested (OK) - MCU resets; "
                  "~3 s programming window opens after the reset")

        if args.firmware_revision:
            send(fd, b"V")
            line = read_line(fd)
            print(f"firmware revision: {line.decode() if line else '??'}")

        if args.name is not None:
            name = args.name.encode("utf-8")[:32].ljust(32, b"\0")
            cmd_simple(fd, "N" + name.hex().upper())
            print(f"name set to {args.name!r} (OK)")

        if args.calibrate_clock:
            cmd_calibrate_clock(fd)

        if args.fetch:
            epoch, interval, softreset, name_bytes, samples = cmd_fetch(fd)
            name = validate_name(name_bytes)
            # protocol carries UTC epoch; CSV shows local time
            base = datetime.datetime.fromtimestamp(epoch)  # local time, naive
            now = int(time.time())  # ground truth for the LAST sample
            n = len(samples)
            interp = args.interpolate_time and n > 1
            with open(args.fetch, "w", newline="") as f:
                f.write(f"# node: {name}\n")
                f.write("timestamp,timestamp_interp,temp_C\n" if interp
                        else "timestamp,temp_C\n")
                for i, h in enumerate(samples):
                    ts = base + datetime.timedelta(minutes=interval * i)
                    row = ts.strftime('%Y-%m-%d %H:%M:%S')
                    if interp:
                        # first sample (i=0) = epoch, last (i=n-1) = host now
                        ti = epoch + (now - epoch) * i / (n - 1)
                        row += "," + datetime.datetime.fromtimestamp(ti).strftime(
                            '%Y-%m-%d %H:%M:%S')
                    f.write(f"{row},{h/2:.1f}\n")
            print(f"node: {name}")
            print(f"wrote {n} samples to {args.fetch} "
                  f"(epoch {epoch} = {base}, interval {interval} min, "
                  f"soft-resets {softreset})")
            if interp:
                dev_span = (n - 1) * interval * 60
                print(f"interpolated times: first sample = on-device epoch, "
                      f"last sample = host now ({now}); on-device span {dev_span}s "
                      f"vs real span {now - epoch}s "
                      f"({(now - epoch) / dev_span:.3f}x)")
    finally:
        os.close(fd)


if __name__ == "__main__":
    main()
