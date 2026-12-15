#!/usr/bin/env python3
"""Bake the cyw43439-btpatch SCO patch into a pico-sdk BT firmware header (cyw43_btfw_43439.h).

Reads the user's own vendor header, appends our register/RAM writes as extra download records before the EOF
record, and writes a new header. The vendor data is never stored in this repo; this runs locally at build time.
  bake_btfw.py --in <sdk cyw43_btfw_43439.h> --writes <bake_writes output> --out <patched header>
"""
import argparse, re, struct, sys

def parse(path):
    t = open(path).read()
    m = re.search(r'\{(.*?)\};', t, re.S)
    b = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', m.group(1)))
    return t[:m.start(1)], t[m.end(0):], b

def records(writes):
    ws = sorted(writes.items(), key=lambda kv: (kv[0] in (0x310204, 0x310208), kv[0]))   # enable bitmaps last
    runs = []
    for a, v in ws:
        w = struct.pack('<I', v)
        if runs and runs[-1][0] + len(runs[-1][1]) == a and len(runs[-1][1]) < 128 and a not in (0x310204, 0x310208): runs[-1][1] += w
        else: runs.append([a, bytearray(w)])
    out, hi = [], None
    for a, d in runs:
        if a >> 16 != hi:
            hi = a >> 16; out.append(bytes([2, 0, 0, 4]) + struct.pack('>H', hi))
        out.append(bytes([len(d), (a >> 8) & 0xff, a & 0xff, 0]) + bytes(d))
    return out

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--in', dest='inp', required=True)
    ap.add_argument('--writes', required=True); ap.add_argument('--out', required=True); a = ap.parse_args()
    pre, post, b = parse(a.inp)
    vl = b[0]
    if b[vl] != 0 or b[-4:] != bytes([0, 0, 0, 1]): sys.exit('bake: unexpected blob layout (version string / EOF record)')
    writes = {}
    for line in open(a.writes):
        if line.strip(): x, y = line.split(); writes[int(x, 16)] = int(y, 16)
    if not writes: sys.exit('bake: no writes')
    if any(0x310000 > k >= 0xD8000 and k < 0x200000 for k in writes): sys.exit('bake: write outside patch RAM/regs')
    recs = records(writes)
    body = b[:-4] + b''.join(recs) + b[-4:]
    body = bytearray(body); body[vl + 1] = (body[vl + 1] + len(recs)) & 0xff     # record-count byte (informational)
    lines = ['  ' + ' '.join('0x%02x,' % c for c in body[i:i + 12]) for i in range(0, len(body), 12)]
    lines[-1] = lines[-1].rstrip(',')
    post = re.sub(r'(cyw43_btfw_43439_len\s*=\s*)\d+', lambda m: m.group(1) + str(len(body)), post)
    open(a.out, 'w').write(pre + '\n' + '\n'.join(lines) + '\n};' + post)
    print('baked %d writes in %d records; blob %d -> %d bytes' % (len(writes), len(recs), len(b), len(body)))

if __name__ == '__main__': main()
