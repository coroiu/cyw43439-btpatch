#!/usr/bin/env python3
"""End-to-end HFP microphone test for the CYW43439 SCO fix.

Drives the btpatch harness firmware (firmware/main.c) over ONE claimed libusb
CDC handle: SLC to a real headset -> open eSCO/SCO audio -> record the
headset-microphone audio that arrives over HCI-SCO into RAM -> dump it ->
build a WAV on the Mac and analyse it (level, dominant frequency).

Success = non-silent audio whose dominant tone matches the stimulus the Mac
played near the headset mic (or, with --no-stimulus, any non-trivial energy).

  python3 tools/e2e/e2e.py --addr AA:BB:CC:DD:EE:FF --secs 5 --out /tmp/mic.wav

Never run alongside cdc_reader.py / cdc_sender.py (same interface).
"""
import argparse, importlib.util, os, re, subprocess, sys, tempfile, time, wave
import numpy as np

here = os.path.dirname(os.path.abspath(__file__))
spec = importlib.util.spec_from_file_location("dump", os.path.join(here, "..", "bt-backplane", "dump.py"))
dump = importlib.util.module_from_spec(spec); spec.loader.exec_module(dump)

class Console:
    def __init__(self):
        self.link = dump.Link(pid=int(os.environ.get("E2E_PID", "0x0009"), 0))
        self.buf = ""
        self.log = []
    def pump(self, t=0.2):
        d = self.link.read_some(int(t * 1000)).decode("ascii", "replace")
        self.buf += d
        out = []
        while "\n" in self.buf:
            ln, self.buf = self.buf.split("\n", 1)
            ln = ln.rstrip("\r")
            self.log.append(ln); out.append(ln)
        return out
    def send(self, cmd):
        print(f">> {cmd}")
        self.link.send(cmd)
    def wait(self, pat, timeout, show=True):
        end = time.time() + timeout
        rx = re.compile(pat)
        while time.time() < end:
            for ln in self.pump(0.2):
                if show and not ln.startswith("RD "):
                    print("   " + ln[:160])
                m = rx.search(ln)
                if m:
                    return m
        return None

def analyse(pcm, rate, stim_hz):
    x = pcm.astype(np.float64)
    rms = float(np.sqrt(np.mean(x ** 2))) if len(x) else 0.0
    peak = int(np.max(np.abs(pcm))) if len(x) else 0
    res = dict(samples=len(x), rms=rms, peak=peak, dom_hz=None, tone_snr_db=None)
    if len(x) > rate // 2 and rms > 0:
        seg = x[len(x) // 5:] if len(x) > rate else x
        w = np.hanning(len(seg)); sp = np.abs(np.fft.rfft(seg * w)) ** 2
        fr = np.fft.rfftfreq(len(seg), 1 / rate)
        sp[fr < 100] = 0
        k = int(np.argmax(sp)); res["dom_hz"] = float(fr[k])
        if stim_hz:
            band = (fr > stim_hz * 0.9) & (fr < stim_hz * 1.1)
            res["tone_snr_db"] = float(10 * np.log10(sp[band].sum() / max(np.median(sp) * band.sum(), 1e-9)))
    return res

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--addr", required=True)
    ap.add_argument("--secs", type=float, default=5)
    ap.add_argument("--out", default="mic.wav")
    ap.add_argument("--codec", default="cvsd", choices=["cvsd", "msbc"])
    ap.add_argument("--stim-hz", type=int, default=1000, help="tone the Mac plays near the headset mic (0 = none)")
    ap.add_argument("--pre", action="append", default=[], help="harness command sent before AUDIO (repeatable)")
    ap.add_argument("--tap", action="store_true", help="capture via controller-RAM tap (TAP) instead of HCI SCO (REC)")
    ap.add_argument("--no-slc", action="store_true", help="SLC already up")
    a = ap.parse_args()

    c = Console()
    c.pump(1.0)
    c.send("STAT"); m = c.wait(r"STAT slc=(\d)", 3)
    if m and m.group(1) == "1":
        a.no_slc = True
    if not a.no_slc:
        c.send(f"SLC {a.addr}")
        if not c.wait(r"HFP SLC established status=0x00", 30):
            print("FAIL: SLC did not come up"); return 2
    time.sleep(1)
    for p in a.pre:
        c.send(p); c.wait("@@never@@", 1.5)
    c.send(f"AUDIO {a.codec}")
    m = c.wait(r"AUDIO result up=(\d) codec=(\d+) fail=(\d)", 20)
    if not m or m.group(1) != "1":
        print("FAIL: audio link did not come up (result=%s)" % (m.group(0) if m else "timeout"))
        c.send("STAT"); c.wait("STAT slc", 3); return 3
    c.send("TXTONE 1")
    stim = None
    if a.stim_hz:
        tf = os.path.join(tempfile.gettempdir(), f"stim{a.stim_hz}.wav")
        t = np.arange(int(48000 * (a.secs + 3))) / 48000
        with wave.open(tf, "wb") as w:
            w.setnchannels(1); w.setsampwidth(2); w.setframerate(48000)
            w.writeframes((0.9 * 32767 * np.sin(2 * np.pi * a.stim_hz * t)).astype("<i2").tobytes())
        stim = subprocess.Popen(["afplay", "-v", os.environ.get("E2E_STIM_VOL", "0.3"), tf])
        time.sleep(1.0)
    if a.tap:
        c.send(f"TAP {int(a.secs * 1000)}")
        mt = c.wait(r"TAP done frames=(\d+) expected=(\d+) torn=(\d+) reads=(\d+) bytes=(\d+)", a.secs + 10)
        m = None
        if mt:
            nb = int(mt.group(5)); print("TAP:", mt.group(0))
            class M:  # reuse the REC reporting below
                def groups(self): return (str(nb), mt.group(1), "0", "1", "1", "0", "0")
            m = M()
    else:
        c.send(f"REC {int(a.secs * 1000)}")
        m = c.wait(r"REC done bytes=(\d+) pkts=(\d+) bad=(\d+) nonzero=(\d+) audio_up=(\d) tx_pkts=(\d+) tx_err=(\d+)", a.secs + 10)
    if stim: stim.terminate()
    if not m:
        print("FAIL: REC never completed"); return 4
    nbytes, pkts, bad, nz, up, txp, txe = map(int, m.groups())
    print(f"REC: bytes={nbytes} pkts={pkts} bad={bad} nonzero_bytes={nz} audio_up={up} tx_pkts={txp} tx_err={txe}")
    c.send("RECDUMP")
    chunks = {}
    end = time.time() + 40
    done = False
    while time.time() < end and not done:
        for ln in c.pump(0.3):
            mm = re.match(r"RD ([0-9a-f]{6}) ([0-9a-f]+)$", ln)
            if mm: chunks[int(mm.group(1), 16)] = bytes.fromhex(mm.group(2))
            if "RECDUMP end" in ln: done = True
    data = b"".join(chunks[k] for k in sorted(chunks))
    missing = sum(1 for o in range(0, nbytes, 48) if o not in chunks)
    print(f"dump: got {len(data)}/{nbytes} bytes, {missing} chunks missing")
    c.send("STAT"); c.wait("STAT slc", 3)
    c.send("LIVE"); c.wait("LIVE (ANSWERED|NO-ANSWER)", 4)
    c.send("AUDIOOFF"); c.wait("AUDIO release", 3)
    pcm = np.frombuffer(data[: len(data) // 2 * 2], dtype="<i2")
    with wave.open(a.out, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(8000); w.writeframes(pcm.tobytes())
    r = analyse(pcm, 8000, a.stim_hz)
    print("ANALYSIS", r, "->", a.out)
    ok = r["rms"] > 8 and (not a.stim_hz or (r["tone_snr_db"] or 0) > 10)
    print("VERDICT:", "PASS (mic audio present%s)" % (", tone detected" if a.stim_hz else "") if ok else "FAIL (silent / no tone)")
    return 0 if ok else 1

if __name__ == "__main__":
    sys.exit(main())
