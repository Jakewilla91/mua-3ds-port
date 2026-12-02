#!/usr/bin/env python3
"""Send fake controller data to a MUA 3DS host, for testing players 2..4 without a second 3DS.

Wire format (big-endian): see include/platform/netpad.h. Networking on the 3DS side is enabled by a config file
(on the SD card: mua_save_netpad.bin; on the host build: ./save_netpad.bin) containing, for example:

    role=host
    port=4950

Usage:
    python3 netpad_send.py <host-ip> --player 2 --buttons A,B --seconds 5
    python3 netpad_send.py <host-ip> --player 3 --buttons A --pulse     # A held half of each second
    python3 netpad_send.py --selftest                                    # no network
Options: --port N (default 4950), --rate HZ (default 60), --lx/--ly/--rx/--ry -1..1, --touch X,Y
"""
import argparse
import socket
import struct
import sys
import time

BUTTONS = {"A": 1 << 0, "B": 1 << 1, "X": 1 << 2, "Y": 1 << 3, "L": 1 << 4, "R": 1 << 5,
           "START": 1 << 6, "SELECT": 1 << 7, "UP": 1 << 8, "DOWN": 1 << 9, "LEFT": 1 << 10, "RIGHT": 1 << 11}
PACKET_SIZE = 24


def stick(v):
    if v != v:
        return 0
    return max(-127, min(127, int(round(max(-1.0, min(1.0, v)) * 127))))


def pack(player, seq, held=0, lx=0.0, ly=0.0, rx=0.0, ry=0.0, touch=None):
    """player is the slot index 1..3 (screen number minus one)."""
    if not 1 <= player <= 3:
        raise ValueError("player index must be 1..3 (players 2..4)")
    tx, ty = touch if touch else (0, 0)
    if touch and not (0 <= tx <= 319 and 0 <= ty <= 239):
        raise ValueError("touch must be within 0..319, 0..239")
    return struct.pack(">4sBBHIbbbbBBHHH", b"MUAP", 2, player, seq & 0xFFFF, held & 0xFFF,
                       stick(lx), stick(ly), stick(rx), stick(ry), 1 if touch else 0, 0, tx, ty, 0)


def parse_buttons(text):
    held = 0
    for name in filter(None, (t.strip().upper() for t in text.split(","))):
        if name not in BUTTONS:
            raise ValueError("unknown button %r (choose from %s)" % (name, ",".join(BUTTONS)))
        held |= BUTTONS[name]
    return held


def selftest():
    # same vector as tests/test_netpad.c
    vec = bytes([77, 85, 65, 80, 2, 2, 0x12, 0x34, 0, 0, 0x08, 0x05, 127, 0x81, 64, 0, 1, 0, 0x01, 0x3F, 0, 0xEF, 0, 0])
    got = pack(2, 0x1234, BUTTONS["A"] | BUTTONS["X"] | BUTTONS["RIGHT"], 1.0, -1.0, 64 / 127, 0.0, (319, 239))
    assert len(got) == PACKET_SIZE
    assert got == vec, (got.hex(), vec.hex())
    assert pack(1, 70000)[6:8] == struct.pack(">H", 70000 & 0xFFFF)
    for bad in (0, 4):
        try:
            pack(bad, 0)
            raise AssertionError("accepted player %d" % bad)
        except ValueError:
            pass
    print("selftest ok")


def main(argv):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("host", nargs="?")
    ap.add_argument("--player", type=int, default=2, help="screen number 2..4 (default 2)")
    ap.add_argument("--port", type=int, default=4950)
    ap.add_argument("--buttons", default="")
    ap.add_argument("--pulse", action="store_true")
    ap.add_argument("--seconds", type=float, default=5.0)
    ap.add_argument("--rate", type=float, default=60.0)
    for a in ("lx", "ly", "rx", "ry"):
        ap.add_argument("--" + a, type=float, default=0.0)
    ap.add_argument("--touch", default="")
    ap.add_argument("--selftest", action="store_true")
    a = ap.parse_args(argv)
    if a.selftest:
        selftest()
        return 0
    if not a.host:
        ap.error("host address required")
    if not 2 <= a.player <= 4:
        ap.error("--player must be 2..4")
    if not 1 <= a.port <= 65535 or not 1 <= a.rate <= 240:
        ap.error("--port 1..65535, --rate 1..240")
    touch = None
    if a.touch:
        x, y = (int(v) for v in a.touch.split(","))
        touch = (x, y)
    held = parse_buttons(a.buttons)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    target = (a.host, a.port)
    start = time.time()
    seq = 0
    while time.time() - start < a.seconds:
        t = time.time() - start
        h = held if (not a.pulse or (t % 1.0) < 0.5) else 0
        seq += 1
        sock.sendto(pack(a.player - 1, seq, h, a.lx, a.ly, a.rx, a.ry, touch), target)
        time.sleep(1.0 / a.rate)
    print("sent %d packets as player %d to %s:%d" % (seq, a.player, a.host, a.port))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
