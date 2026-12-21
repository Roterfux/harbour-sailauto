#!/usr/bin/env python3
"""Tiny ELM327 WLAN adapter simulator for testing SailAuto's OBD2 support.

    python3 tools/elm327_sim.py [--port 35000] [--dtc P0420,U0100] [--slow]

Answers AT commands and mode 01 / 03 like a car with ISO 15765-4 CAN
(protocol 6). Values move a little so the app sees changes.
"""
import argparse
import math
import socket
import threading
import time

SUPPORTED = [0x01, 0x04, 0x05, 0x0B, 0x0C, 0x0D, 0x0F, 0x10, 0x11, 0x1F, 0x21, 0x2F, 0x31, 0x33,
             0x42, 0x46, 0x49, 0x5C, 0x5E, 0x62, 0x63, 0xA6]


def mask(base):
    m = 0
    for p in SUPPORTED:
        if base < p <= base + 32:
            m |= 0x80000000 >> (p - base - 1)
    if any(p > base + 32 for p in SUPPORTED):
        m |= 1
    return m


def pid_bytes(pid, t, dtcs):
    rpm = 1800 + 600 * math.sin(t / 5)
    kmh = 80 + 20 * math.sin(t / 7)
    v = {
        0x01: [0x80 | len(dtcs) if dtcs else 0, 0x07, 0xE5, 0x00],
        0x04: [int(40 * 2.55 + 20 * math.sin(t))],
        0x05: [90 + 40],
        0x0B: [130],
        0x0C: [int(rpm * 4) >> 8, int(rpm * 4) & 0xFF],
        0x0D: [int(kmh)],
        0x0F: [25 + 40],
        0x10: [int(1500 + 500 * math.sin(t)) >> 8, int(1500 + 500 * math.sin(t)) & 0xFF],
        0x11: [int(30 * 2.55)],
        0x1F: [int(t) >> 8, int(t) & 0xFF],
        0x21: [0, 0],
        0x2F: [int(55 * 2.55)],
        0x31: [0x12, 0x34],
        0x33: [98],
        0x42: [0x37, 0x6E],
        0x46: [4 + 40],
        0x49: [int(25 * 2.55)],
        0x5C: [98 + 40],
        0x5E: [0, int(6.2 * 20)],
        0x62: [125 + 35],
        0x63: [1, 0x54],
        0xA6: [0, 0x1D, 0x4C, 0x5A],
    }
    return v.get(pid)


def handle(conn, args):
    echo = True
    spaces = True
    searched = False
    buf = b""
    t0 = time.time()
    conn.sendall(b"\r>")
    while True:
        d = conn.recv(256)
        if not d:
            return
        buf += d
        while b"\r" in buf:
            line, buf = buf.split(b"\r", 1)
            cmd = line.decode().strip().upper().replace(" ", "")
            if not cmd:
                continue
            out = []
            if echo:
                out.append(cmd)
            if cmd == "ATZ":
                time.sleep(0.3)
                out.append("ELM327 v1.5")
                echo = True
            elif cmd == "ATE0":
                echo = False
                out.append("OK")
            elif cmd == "ATS0":
                spaces = False
                out.append("OK")
            elif cmd == "ATDPN":
                out.append("A6")
            elif cmd.startswith("AT"):
                out.append("OK")
            elif cmd == "03":
                codes = [c for c in args.dtc.split(",") if c]
                raw = [len(codes)]
                for c in codes:
                    k = "PCBU".index(c[0]) << 14 | int(c[1]) << 12 | int(c[2:], 16)
                    raw += [k >> 8, k & 0xFF]
                h = "43" + "".join("%02X" % b for b in raw)
                if len(raw) <= 6:
                    out.append(h)
                else:  # multi-frame, like the real adapter
                    out.append("%03X" % (len(raw) + 1))
                    chunks = [h[:12]] + [h[12 + i:12 + i + 14] for i in range(0, len(h) - 12, 14)]
                    for i, c in enumerate(chunks):
                        out.append("%d:%s" % (i, c))
            elif len(cmd) == 4 and cmd.startswith("01"):
                pid = int(cmd[2:], 16)
                if not searched:
                    searched = True
                    out.append("SEARCHING...")
                    time.sleep(0.5)
                if pid % 0x20 == 0:
                    b = mask(pid).to_bytes(4, "big")
                    data = list(b)
                else:
                    data = pid_bytes(pid, time.time() - t0, args.dtc) if pid in SUPPORTED else None
                if data is None:
                    out.append("NO DATA")
                else:
                    sep = " " if spaces else ""
                    out.append(sep.join(["41", "%02X" % pid] + ["%02X" % x for x in data]))
            else:
                out.append("?")
            if args.slow:
                time.sleep(0.05)
            conn.sendall(("\r".join(out) + "\r\r>").encode())


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=35000)
    ap.add_argument("--dtc", default="", help="stored fault codes, e.g. P0420,U0100")
    ap.add_argument("--slow", action="store_true", help="50 ms per answer, like a real adapter")
    args = ap.parse_args()
    s = socket.socket()
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("127.0.0.1", args.port))
    s.listen(2)
    while True:
        c, _ = s.accept()
        threading.Thread(target=handle, args=(c, args), daemon=True).start()


if __name__ == "__main__":
    main()
