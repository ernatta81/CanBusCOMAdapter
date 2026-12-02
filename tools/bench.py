#!/usr/bin/env python3
"""Throughput benchmark for CanBusCOMAdapter.

Default ("echo") mode puts the adapter in Seeed "loopback + silent" mode:
every frame sent by the PC is echoed back by the firmware without touching
the bus, so the test measures the USB link and the firmware pipeline in both
directions at the same time (no CAN bus needed).

--bus mode uses Seeed "loopback" mode instead: frames are really transmitted
by the CAN controller at the chosen bitrate and received back through the
transceiver (self-reception, no ACK needed). The PC sends faster than the bus
can carry, like a file download with ISO-TP STmin = 0, so this checks that
the adapter holds the PC back instead of dropping frames.
WARNING: in --bus mode the test frames (ID 0x123) go out on the CAN wires.
Disconnect the adapter from any real bus (vehicle, machine) first; the Unit
CAN must stay plugged into the CoreS3.

Each frame carries a sequence number, so lost, reordered or corrupted frames
are detected.

    pip install pyserial
    python tools/bench.py COM5                  # 10 s, variable-length frames
    python tools/bench.py COM5 --fixed          # 20-byte fixed frames
    python tools/bench.py COM5 --seconds 30 --rate 5000   # limit to 5000 frames/s
    python tools/bench.py COM5 --bus --speed 500          # real bus timing, 500 kbit/s

At the end the adapter is put back in Seeed mode, 500 kbit/s, normal mode.
"""

import argparse
import struct
import sys
import threading
import time

import serial

FRAME_ID = 0x123
SPEED_CODES = {1000: 0x01, 800: 0x02, 500: 0x03, 400: 0x04, 250: 0x05, 200: 0x06, 125: 0x07, 100: 0x08,
               50: 0x09, 20: 0x0A, 10: 0x0B, 5: 0x0C}
MODE_LOOPBACK = 0x01           # transmitted on the wires, received back (no ACK needed)
MODE_LOOPBACK_SILENT = 0x03    # echoed by the firmware, bus untouched


def checksum(frame):
    return sum(frame[2:19]) & 0xFF


def settings(speed, mode, fixed):
    cmd = bytearray([0xAA, 0x55, 0x02 if fixed else 0x12, speed, 0x01])
    cmd += bytes(8)                      # filter ID, mask ID (0 = accept all)
    cmd += bytes([mode, 0x00, 0, 0, 0, 0])
    cmd.append(checksum(cmd + b"\x00"))
    return bytes(cmd)


def encode(seq, fixed):
    data = struct.pack("<II", seq, seq ^ 0xA5A5A5A5)
    if fixed:
        f = bytearray([0xAA, 0x55, 0x01, 0x01, 0x01]) + struct.pack("<I", FRAME_ID)
        f += bytes([8]) + data + b"\x00"
        f.append(checksum(f + b"\x00"))
        return bytes(f)
    return bytes([0xAA, 0xC8]) + struct.pack("<H", FRAME_ID) + data + b"\x55"


class Receiver(threading.Thread):
    def __init__(self, port):
        super().__init__(daemon=True)
        self.port = port
        self.running = True
        self.count = 0
        self.bytes = 0
        self.lost = 0
        self.reordered = 0
        self.corrupt = 0
        self.expected = 0
        self.first = None
        self.last = None

    def frame(self, data):
        seq, check = struct.unpack("<II", data)
        if check != seq ^ 0xA5A5A5A5:
            self.corrupt += 1
            return
        now = time.perf_counter()
        if self.first is None:
            self.first = now
        self.last = now
        self.count += 1
        if seq > self.expected:
            self.lost += seq - self.expected
        elif seq < self.expected:
            self.reordered += 1
            return
        self.expected = seq + 1

    def run(self):
        buf = bytearray()
        while self.running:
            chunk = self.port.read(max(1, self.port.in_waiting))
            if not chunk:
                continue
            self.bytes += len(chunk)
            buf += chunk
            while len(buf) >= 2:
                if buf[0] != 0xAA:
                    del buf[0]
                    continue
                if buf[1] == 0x55:          # fixed 20-byte frame (or status reply)
                    if len(buf) < 20:
                        break
                    f = bytes(buf[:20])
                    del buf[:20]
                    if f[2] == 0x01 and checksum(f) == f[19] and f[9] == 8:
                        self.frame(f[10:18])
                    continue
                if (buf[1] & 0xC0) != 0xC0:
                    del buf[0]
                    continue
                length = 2 + (4 if buf[1] & 0x20 else 2) + (buf[1] & 0x0F) + 1
                if len(buf) < length:
                    break
                f = bytes(buf[:length])
                del buf[:length]
                if f[-1] != 0x55:
                    self.corrupt += 1
                    continue
                if f[1] == 0xC8:
                    self.frame(f[4:12])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("port")
    ap.add_argument("--seconds", type=float, default=10.0)
    ap.add_argument("--fixed", action="store_true", help="use 20-byte fixed frames")
    ap.add_argument("--rate", type=int, default=0, help="max frames/s sent (0 = as fast as possible)")
    ap.add_argument("--batch", type=int, default=32, help="frames per write() call")
    ap.add_argument("--bus", action="store_true",
                    help="transmit on the CAN wires (loopback through the transceiver); disconnect any real bus first")
    ap.add_argument("--speed", type=int, default=0, choices=sorted(SPEED_CODES),
                    help="CAN bitrate in kbit/s (default 1000 for echo, 500 for --bus)")
    args = ap.parse_args()
    speed = args.speed or (500 if args.bus else 1000)
    mode = MODE_LOOPBACK if args.bus else MODE_LOOPBACK_SILENT
    if args.bus:
        print(f"Bus mode, {speed} kbit/s: test frames go out on the CAN wires (no other node may be connected).")

    port = serial.Serial(args.port, 2000000, timeout=0.05, write_timeout=5)
    port.dtr = True
    port.rts = True
    time.sleep(0.3)
    port.write(bytes([0xAA, 0x55, 0x10, 0x00, 0x10]))   # clear receive-ID list
    port.write(settings(SPEED_CODES[speed], mode, args.fixed))
    time.sleep(0.5)
    port.reset_input_buffer()

    rx = Receiver(port)
    rx.start()
    sent = 0
    sent_bytes = 0
    start = time.perf_counter()
    end = start + args.seconds
    next_report = start + 1.0
    try:
        while time.perf_counter() < end:
            if args.rate:
                due = int((time.perf_counter() - start) * args.rate)
                if sent >= due:
                    time.sleep(0.0005)
                    continue
            chunk = b"".join(encode(sent + i, args.fixed) for i in range(args.batch))
            port.write(chunk)
            sent += args.batch
            sent_bytes += len(chunk)
            now = time.perf_counter()
            if now >= next_report:
                el = now - start
                print(f"  {el:5.1f}s  TX {sent / el:8.0f} fr/s  RX {rx.count / el:8.0f} fr/s  "
                      f"lost {rx.lost}  corrupt {rx.corrupt}")
                next_report += 1.0
    except serial.SerialTimeoutException:
        print("  write timeout: the adapter stopped accepting data")
    tx_time = time.perf_counter() - start

    time.sleep(1.0)                      # let the last echoes arrive
    rx.running = False
    rx.join(timeout=1)
    port.write(settings(0x03, 0x00, False))   # back to 500 kbit/s, normal, variable
    time.sleep(0.2)
    port.close()

    rx_time = (rx.last - rx.first) if rx.first and rx.last and rx.last > rx.first else tx_time
    missing = sent - rx.count
    print()
    print(f"Mode            : {'bus (loopback through the transceiver)' if args.bus else 'echo (USB only)'}, {speed} kbit/s")
    print(f"Format          : {'fixed 20-byte' if args.fixed else 'variable (13 bytes/frame)'}")
    print(f"Sent            : {sent} frames, {sent / tx_time:.0f} frames/s, {sent_bytes / tx_time / 1024:.1f} KiB/s")
    print(f"Received        : {rx.count} frames, {rx.count / rx_time:.0f} frames/s, {rx.bytes / rx_time / 1024:.1f} KiB/s")
    print(f"Missing / lost  : {missing} / {rx.lost}")
    print(f"Reordered       : {rx.reordered}")
    print(f"Corrupt         : {rx.corrupt}")
    if args.bus:
        # 8-byte standard frame: 111 bits + 3 interframe bits, plus up to ~20 stuff bits
        print(f"Reference       : the bus carries at most {speed * 1000 // 134}-{speed * 1000 // 114} frames/s"
              " of this kind; a lower TX rate is the adapter holding the PC back (correct)")
    else:
        print("Reference       : a fully loaded 1 Mbit/s bus carries about 8000 frames/s (8-byte frames)")
    ok = missing == 0 and rx.corrupt == 0 and rx.reordered == 0
    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
