#!/usr/bin/env python3
"""Install call counters on specific ROM function entries (dev tool). usage: probe.py install 0xADDR... | read | clear
Counters live at 0xD5F00.. (patch RAM, outside the library's scratch); slots 20.. ; stubs at 0xD1000."""
import sys, os, struct, importlib.util
here = os.path.dirname(os.path.abspath(__file__))
def load(n, p):
    s = importlib.util.spec_from_file_location(n, os.path.join(here, p)); m = importlib.util.module_from_spec(s); s.loader.exec_module(m); return m
hk = load("hook", "hook.py")
rom = open(os.path.join(here, "..", "..", "dumps", "bt_rom_full.bin"), "rb").read()
CTR = 0xD5F00; SLOT0 = 20; STUB0 = 0xD1000; LST = "/tmp/probe_list"
import capstone
md = capstone.Cs(capstone.CS_ARCH_ARM, capstone.CS_MODE_THUMB + capstone.CS_MODE_MCLASS)
def cands(lo, hi):
    o = []
    for a in range(lo, hi, 4):
        ins = list(md.disasm(rom[a:a+4], a))
        if sum(i.size for i in ins) != 4 or not ins[0].mnemonic.startswith("push"): continue
        if any(("pc" in i.op_str) or i.mnemonic[0] == "b" or i.mnemonic.startswith("cb") for i in ins): continue
        o.append(a)
    return o
if sys.argv[1] in ("install", "range"):
    if sys.argv[1] == "range":
        sites = [s for lo, hi in zip(sys.argv[2::2], sys.argv[3::2]) for s in cands(int(lo, 0), int(hi, 0))][:30]
    else:
        sites = [int(x, 0) & ~1 for x in sys.argv[2:]]
    con = hk.Con()
    con.cmd("BTWR %x %s" % (CTR, "00" * 32)); con.cmd("BTWR %x %s" % (CTR + 32, "00" * 32))
    for i, a in enumerate(sites):
        asm = "push {r0,r1}\nldr r0,=%#x\nldr r1,[r0]\nadds r1,#1\nstr r1,[r0]\npop {r0,r1}\n.byte %s\nldr ip,=%#x\nbx ip\n" % (CTR + 4*i, ",".join(str(b) for b in rom[a:a+4]), a + 5)
        h, s = hk.assemble(asm, a, STUB0 + 0x40 * i); hk.install(con, h, s, a, STUB0 + 0x40 * i, SLOT0 + i)
    open(LST, "w").write(" ".join(hex(a) for a in sites)); print("installed", len(sites))
else:
    sites = [int(x, 16) for x in open(LST).read().split()]; con = hk.Con()
    b = b""
    for off in range(0, 4 * len(sites), 64):
        n = min(64, 4 * len(sites) - off)
        out = con.cmd("BTRD %x %d" % (CTR + off, n), 0.5)
        l = [x for x in out.splitlines() if "BTRD %x" % (CTR + off) in x][-1]
        b += bytes(int(x, 16) for x in l.split("=")[-1].split())
    print(" ".join("%x:%d" % (a, struct.unpack_from("<I", b, 4*i)[0]) for i, a in enumerate(sites)))
