#!/usr/bin/env python3
"""Run SCO playback+mic for N seconds and print the controller-side glitch counters.
usage: BT_PID=0x0009 glitch_test.py [seconds]   (run tools/patch/bringup.sh first)"""
import importlib.util, time, os, sys, struct
here = os.path.dirname(os.path.abspath(__file__))
s = importlib.util.spec_from_file_location("hook", os.path.join(here, "hook.py")); h = importlib.util.module_from_spec(s); s.loader.exec_module(h)
secs = float(sys.argv[1]) if len(sys.argv) > 1 else 30
c = h.Con()
def stat():
    l = [x for x in c.cmd("STAT", 1.0).splitlines() if x.startswith("STAT")]
    return l[0] if l else "-"
def mstat():
    l = [x for x in c.cmd("MSTAT", 0.8).splitlines() if x.startswith("MSTAT")]
    return dict(kv.split("=") for kv in l[-1].split()[1:]) if l else {}
c.cmd("BTWR d6c10 " + "00" * 32, 0.4)
m0 = mstat()
c.cmd("TXTONE 1", 0.2); c.cmd("TXEN 1", 0.2); t0 = time.time(); print("TONE ON", flush=True)
def rd(addr, n):
    o = c.cmd("BTRD %x %d" % (addr, n), 0.3); l = [x for x in o.splitlines() if "BTRD %x" % addr in x]
    return bytes(int(x, 16) for x in l[0].split("=")[1].split()) if l else b""
timeline = []
while time.time() - t0 < secs:
    bm = rd(0x310204, 4); p = rd(0xd6c00, 8); fl = rd(0x206776, 2); st = stat()
    t = time.time() - t0
    timeline.append("t=%4.1f bitmap=%s P=%d fill=%d %s" % (t, bm.hex() or "-", p[0] if p else -1, int.from_bytes(fl, "little") if fl else -1, st[st.find("rx_pkts"):][:48]))
    print(timeline[-1], flush=True)
    if bm and int.from_bytes(bm, "little") == 0: print("CORE RESET DETECTED", flush=True); break
o = c.cmd("BTRD d6c10 32", 1.0); l = [x for x in o.splitlines() if "BTRD d6c10" in x]
b = bytes(int(x, 16) for x in l[0].split("=")[1].split()); v = struct.unpack_from("<8I", b)
print("COUNTERS tx_ring_overflow=%d tx_underrun=%d mic_skipped=%d mic_alloc_fail=%d" % (v[0], v[1], v[2], v[3]), flush=True)
m1 = mstat()
if m0 and m1:
    d = {k: int(m1[k]) - int(m0[k]) for k in ("good", "zero", "bad", "pcm", "enc_short")}
    print("MSBC good=%d bad(PLC)=%d zero=%d pcm=%d enc_short=%d peak=%s" % (d["good"], d["bad"], d["zero"], d["pcm"], d["enc_short"], m1["peak"]), flush=True)
c.cmd("TXTONE 0", 0.3); print("TONE OFF", flush=True)
