#!/usr/bin/env python3
"""Dump CYW43439 BT-core address space to a binary file (READ-ONLY).

Drives the harness firmware's BTDUMP command (Pimoroni/CYW43 boards, HCI up,
audio idle) over ONE claimed libusb handle on the CDC-Data interface: write the
command, read the reply on the same handle. Never run another CDC tool alongside
it (they claim the same interface). Never opens a tty.

  python3 dump.py 0x0 0x1000 rom.bin
  python3 dump.py 0x21E000 0x1000 ram.bin [--chunk 256] [--gap 0.3]

The range is requested in --chunk byte pieces; any line missing from a reply
(the CDC console is not line-atomic and can drop) is re-requested, up to
--retries times. Stops at once on a firmware error line or a timeout.
"""
from __future__ import annotations

import argparse
import re
import sys
import time

import usb.core
import usb.util

LINE = re.compile(r"BTDUMP ([0-9a-fA-F]{8}): ((?:[0-9A-F]{2} )+)")
DONE = re.compile(r"BTDUMP done ([0-9a-fA-F]+) (\d+)")


def backend():
    import usb.backend.libusb1 as lb
    for c in (None, "/opt/homebrew/lib/libusb-1.0.dylib", "/usr/local/lib/libusb-1.0.dylib"):
        b = lb.get_backend(find_library=(lambda _p, c=c: c)) if c else lb.get_backend()
        if b:
            return b
    sys.exit("no libusb backend")


class Link:
    def __init__(self, vid=0x2E8A, pid=0x000C):
        self.dev = usb.core.find(idVendor=vid, idProduct=pid, backend=backend())
        if self.dev is None:
            sys.exit("device not found")
        self.iface = self.in_ep = self.out_ep = None
        for cfg in self.dev:
            for i in cfg:
                if i.bInterfaceClass == 0x0A:
                    self.iface = i
                    for ep in i:
                        if usb.util.endpoint_direction(ep.bEndpointAddress) == usb.util.ENDPOINT_IN:
                            self.in_ep = ep
                        else:
                            self.out_ep = ep
                    break
            if self.iface is not None:
                break
        if self.iface is None or not self.in_ep or not self.out_ep:
            sys.exit("no CDC-Data interface")
        try:
            if self.dev.is_kernel_driver_active(self.iface.bInterfaceNumber):
                self.dev.detach_kernel_driver(self.iface.bInterfaceNumber)
        except Exception:
            pass
        usb.util.claim_interface(self.dev, self.iface.bInterfaceNumber)

    def close(self):
        try:
            usb.util.release_interface(self.dev, self.iface.bInterfaceNumber)
        finally:
            usb.util.dispose_resources(self.dev)

    def read_some(self, timeout_ms=200):
        try:
            return bytes(self.dev.read(self.in_ep.bEndpointAddress, 512, timeout=timeout_ms))
        except usb.core.USBTimeoutError:
            return b""

    def drain(self, quiet_s=0.5, max_s=30):
        """Discard backlog (boot log etc.) until the line is quiet."""
        end = time.time() + max_s
        last = time.time()
        while time.time() < end and time.time() - last < quiet_s:
            if self.read_some(100):
                last = time.time()

    def send(self, line):
        self.dev.write(self.out_ep.bEndpointAddress, (line + "\n").encode(), timeout=1000)


def fetch(link, addr, n, timeout_s):
    """One BTDUMP request. Returns ({abs_addr: 16-byte-or-less bytes}, error|None)."""
    got = {}
    link.send(f"BTDUMP {addr:X} {n}")
    buf = ""
    end = time.time() + timeout_s
    while time.time() < end:
        buf += link.read_some().decode("ascii", "replace")
        while "\n" in buf:
            ln, buf = buf.split("\n", 1)
            if "BTDUMP" not in ln:
                continue
            if "error" in ln or "refused" in ln or "usage" in ln:
                return got, ln.strip()
            m = LINE.search(ln)
            if m:
                got[int(m.group(1), 16)] = bytes.fromhex(m.group(2))
            elif DONE.search(ln):
                return got, None
    return got, "timeout"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("addr", type=lambda s: int(s, 0))
    ap.add_argument("length", type=lambda s: int(s, 0))
    ap.add_argument("out")
    ap.add_argument("--chunk", type=int, default=256)
    ap.add_argument("--gap", type=float, default=0.3, help="seconds between commands")
    ap.add_argument("--retries", type=int, default=3)
    ap.add_argument("--timeout", type=float, default=10.0, help="per-request reply timeout")
    a = ap.parse_args()
    if a.chunk % 16:
        sys.exit("--chunk must be a multiple of 16")

    link = Link()
    out = bytearray()
    try:
        link.drain()
        pos = 0
        while pos < a.length:
            n = min(a.chunk, a.length - pos)
            base = a.addr + pos
            want = {base + o: min(16, n - o) for o in range(0, n, 16)}
            have = {}
            for attempt in range(a.retries + 1):
                missing = sorted(k for k in want if k not in have)
                if not missing:
                    break
                lo = missing[0]
                hi = missing[-1] + want[missing[-1]]
                time.sleep(a.gap)
                got, err = fetch(link, lo, hi - lo, a.timeout)
                if err and not got and attempt == a.retries:
                    sys.exit(f"FAILED at {lo:08X}: {err}")
                if err and err != "timeout":
                    sys.exit(f"STOP at {lo:08X}: {err}")
                for k, v in got.items():
                    if k in want and len(v) == want[k]:
                        have[k] = v
            missing = [k for k in want if k not in have]
            if missing:
                sys.exit(f"STOP: {len(missing)} lines missing near {missing[0]:08X} after retries "
                         f"(last good: {pos + a.addr - 1:08X})")
            for k in sorted(want):
                out += have[k]
            pos += n
            print(f"# ok through {a.addr + pos - 1:08X}", file=sys.stderr)
    finally:
        link.close()
        open(a.out, "wb").write(bytes(out))
    print(f"wrote {len(out)} bytes to {a.out}")


if __name__ == "__main__":
    main()
