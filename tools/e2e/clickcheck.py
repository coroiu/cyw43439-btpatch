#!/usr/bin/env python3
"""Click detector: fit a sine (given/auto freq) to a WAV, subtract it, report residual spikes/sec.
usage: clickcheck.py file.wav [freq_hz]"""
import sys, wave, numpy as np
w = wave.open(sys.argv[1]); sr = w.getframerate(); x = np.frombuffer(w.readframes(w.getnframes()), '<i2').astype(float)
x = x[sr//2:]  # skip 0.5 s start-up
n = np.arange(len(x)); f = float(sys.argv[2]) if len(sys.argv) > 2 else np.argmax(np.abs(np.fft.rfft(x*np.hanning(len(x)))))*sr/len(x)
best = None
for df in np.linspace(-3, 3, 61):  # refine frequency
    A = np.c_[np.sin(2*np.pi*(f+df)*n/sr), np.cos(2*np.pi*(f+df)*n/sr)]
    c, *_ = np.linalg.lstsq(A, x, rcond=None); r = x - A@c
    if best is None or r.std() < best[0]: best = (r.std(), f+df, r)
sd, f, r = best
# windowed: robust sigma from median absolute deviation of the sample-to-sample residual diff
d = np.diff(r); mad = np.median(np.abs(d - np.median(d)))*1.4826 or 1
spikes = np.where(np.abs(d) > 8*mad)[0]
groups = [s for i, s in enumerate(spikes) if i == 0 or s - spikes[i-1] > 8]
print("%s: %.1f s, tone %.1f Hz, rms %.0f, resid rms %.1f, SNR %.1f dB, clicks(>8 sigma) %d = %.2f/s" % (
    sys.argv[1], len(x)/sr, f, x.std(), r.std(), 20*np.log10(x.std()/max(r.std(),1e-9)), len(groups), len(groups)/(len(x)/sr)))
