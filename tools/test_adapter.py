#!/usr/bin/env python3
"""Bench test for CanBusCOMAdapter (no CAN bus needed).

Uses loopback mode of the Seeed protocol, so the adapter receives its own
frames without any other node on the bus, then checks the SLCAN replies.

    pip install pyserial
    python tools/test_adapter.py COM5

The receive-ID list (Seeed command 0x10) is cleared first, because a saved
list would filter the echoed frames. At the end the adapter is put back in
Seeed mode, 500 kbit/s, normal mode.
"""

import struct
import sys
import time

import serial


def checksum(frame):
    return sum(frame[2:19]) & 0xFF


def seeed_settings(speed=0x03, frame_type=0x01, mode=0x00, one_shot=False, fixed=False):
    cmd = bytearray([0xAA, 0x55, 0x02 if fixed else 0x12, speed, frame_type])
    cmd += bytes(4)  # filter ID
    cmd += bytes(4)  # mask ID (0 = accept everything)
    cmd += bytes([mode, 0x01 if one_shot else 0x00, 0, 0, 0, 0])
    cmd.append(checksum(cmd + b"\x00"))
    return bytes(cmd)


def seeed_frame(can_id, data, ext=False):
    info = 0xC0 | (0x20 if ext else 0) | len(data)
    out = bytearray([0xAA, info])
    out += struct.pack("<I" if ext else "<H", can_id)
    out += bytes(data)
    out.append(0x55)
    return bytes(out)


def read_seeed_frames(port, timeout=1.0):
    """Parse variable-length data frames and 20-byte replies."""
    frames, replies = [], []
    buf = bytearray()
    end = time.time() + timeout
    while time.time() < end:
        buf += port.read(port.in_waiting or 1)
        while len(buf) >= 2:
            if buf[0] != 0xAA:
                buf.pop(0)
                continue
            if buf[1] == 0x55:
                if len(buf) < 20:
                    break
                replies.append(bytes(buf[:20]))
                del buf[:20]
                continue
            info = buf[1]
            ext = bool(info & 0x20)
            dlc = info & 0x0F
            length = 2 + (4 if ext else 2) + dlc + 1
            if len(buf) < length:
                break
            raw = bytes(buf[:length])
            del buf[:length]
            if raw[-1] != 0x55:
                continue
            can_id = struct.unpack("<I" if ext else "<H", raw[2:6] if ext else raw[2:4])[0]
            frames.append((can_id, ext, raw[(6 if ext else 4):-1]))
    return frames, replies


def slcan_cmd(port, cmd, timeout=0.5):
    port.write(cmd.encode() + b"\r")
    end = time.time() + timeout
    out = bytearray()
    while time.time() < end:
        out += port.read(port.in_waiting or 1)
        if out.endswith(b"\r") or out.endswith(b"\a"):
            break
    return bytes(out)


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    ok = True
    # DTR and RTS asserted together never reset the ESP32-S3.
    port = serial.Serial(sys.argv[1], 2000000, timeout=0.05, dsrdtr=False, rtscts=False)
    port.dtr = True
    port.rts = True
    time.sleep(0.3)
    port.reset_input_buffer()

    print("[Seeed] clear receive-ID list, loopback mode, 500 kbit/s")
    port.write(bytes([0xAA, 0x55, 0x10, 0x00, 0x10]))
    port.write(seeed_settings(mode=0x01))
    time.sleep(0.2)
    sent = [(0x123, False, bytes([1, 2, 3, 4, 5, 6, 7, 8])), (0x18FF50E5, True, bytes([0xAA, 0x55])), (0x7FF, False, b"")]
    for can_id, ext, data in sent:
        port.write(seeed_frame(can_id, data, ext))
    frames, _ = read_seeed_frames(port, 1.0)
    for item in sent:
        found = item in frames
        ok &= found
        print(f"  echo {item[0]:X} {'OK' if found else 'MISSING'}")

    print("[Seeed] status query")
    query = bytearray([0xAA, 0x55, 0x04] + [0] * 16)
    query.append(checksum(query + b"\x00"))
    port.write(bytes(query))
    _, replies = read_seeed_frames(port, 0.5)
    status = [r for r in replies if r[2] == 0x04]
    if status and checksum(status[0]) == status[0][19]:
        print(f"  reply {status[0].hex(' ')}")
    else:
        ok = False
        print("  no valid status reply")

    print("[SLCAN] automatic protocol switch")
    for cmd, expect in (("C", b"\r"), ("V", b"V"), ("N", b"N"), ("S6", b"\r"), ("L", b"\r"), ("F", b"F"), ("C", b"\r"), ("S", b"\a")):
        reply = slcan_cmd(port, cmd)
        good = reply.startswith(expect)
        ok &= good
        print(f"  {cmd:3s} -> {reply!r} {'OK' if good else 'UNEXPECTED'}")

    print("[Seeed] back to normal mode, 500 kbit/s")
    port.write(seeed_settings(mode=0x00))
    time.sleep(0.2)
    port.close()
    print("RESULT:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
