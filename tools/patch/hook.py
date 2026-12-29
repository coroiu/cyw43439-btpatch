#!/usr/bin/env python3
"""Assemble a Thumb-2 hook and install it into the running BT core over the harness console.

  hook.py <asmfile> --site 0x5aca8 --stub 0xd7c00 --slot 52 [--cap 0x212100]

The asm file holds the STUB body only; `.set RET, <addr|1>` is up to the file. The 4-byte word at
--site (must be 4-aligned, ROM) is replaced by `b.w stub` through patchram slot --slot. Needs the
arm-none-eabi toolchain in PATH and the harness running (BT_PID, default 0x0009)."""
import argparse, os, subprocess, sys, tempfile, time, importlib.util
here = os.path.dirname(os.path.abspath(__file__))

def load_dump():   # only the live console needs it (and pyusb): assembling the stubs must work without either
    spec = importlib.util.spec_from_file_location("dump", os.path.join(here, "..", "bt-backplane", "dump.py"))
    dump = importlib.util.module_from_spec(spec); spec.loader.exec_module(dump)
    return dump

def assemble(asm, site, stub):
    d = tempfile.mkdtemp()
    open(f"{d}/s.S", "w").write(".syntax unified\n.thumb\n.section .hook,\"ax\"\nhook: b.w stub\n.section .stub,\"ax\"\n.thumb_func\nstub:\n" + asm + "\n.ltorg\n")
    open(f"{d}/l.ld", "w").write("SECTIONS { .hook %#x : { *(.hook) } .stub %#x : { *(.stub) } }" % (site, stub))
    def run(*a): subprocess.check_call(a, cwd=d)
    run("arm-none-eabi-gcc", "-c", "-mcpu=cortex-m3", "-mthumb", "s.S", "-o", "s.o")
    run("arm-none-eabi-ld", "-T", "l.ld", "s.o", "-o", "s.elf")
    run("arm-none-eabi-objcopy", "-O", "binary", "-j", ".hook", "s.elf", "h.bin")
    run("arm-none-eabi-objcopy", "-O", "binary", "-j", ".stub", "s.elf", "t.bin")
    return open(f"{d}/h.bin", "rb").read(), open(f"{d}/t.bin", "rb").read()

class Con:
    def __init__(self):
        self.l = load_dump().Link(pid=int(os.environ.get("BT_PID", "0x0009"), 0)); self.l.drain(0.3, 3)
    def cmd(self, c, wait=0.35):
        self.l.send(c); end = time.time() + wait; out = ""
        while time.time() < end: out += self.l.read_some(100).decode("ascii", "replace")
        return out

def install(con, hook, stub, site, stubaddr, slot):
    assert site % 4 == 0 and stubaddr % 4 == 0
    stub = stub + b"\0" * (-len(stub) % 4)
    for i in range(0, len(stub), 32):
        con.cmd("BTWR %x %s" % (stubaddr + i, stub[i:i+32].hex()))
    con.cmd("BTWR %x %s" % (0xD0000 + 4 * slot, hook.hex()))
    con.cmd("BTWR %x %s" % (0x310000 + 4 * slot, (site >> 2).to_bytes(4, "little").hex()))
    reg = 0x310204 + 4 * (slot // 32)
    out = con.cmd("BTRD %x 4" % reg)
    cur = bytes(int(x, 16) for x in out.split("=")[-1].split()[:4]) if "=" in out else b"\0" * 4
    val = int.from_bytes(cur, "little") | (1 << (slot % 32))
    con.cmd("BTWR %x %s" % (reg, val.to_bytes(4, "little").hex()))

if __name__ == "__main__":
    ap = argparse.ArgumentParser(); ap.add_argument("asm"); ap.add_argument("--site", type=lambda x: int(x, 0), required=True)
    ap.add_argument("--stub", type=lambda x: int(x, 0), required=True); ap.add_argument("--slot", type=int, required=True)
    a = ap.parse_args()
    hook, stub = assemble(open(a.asm).read(), a.site, a.stub)
    con = Con(); install(con, hook, stub, a.site, a.stub, a.slot)
    print("installed", len(stub), "stub bytes; hook word", hook.hex())
