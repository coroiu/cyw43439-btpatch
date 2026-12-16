#!/usr/bin/env python3
"""Bake the cyw43439-btpatch SCO patch into a pico-sdk BT firmware header (cyw43_btfw_43439.h).

Reads the user's own vendor header, appends our register/RAM writes as extra download records before the EOF
record, and writes a new header. The vendor data is never stored in this repo; this runs locally at build time.
  bake_btfw.py --in <sdk cyw43_btfw_43439.h> --writes <bake_writes output> --out <patched header>
"""
import argparse, os, re, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

def parse(path):
    t = open(path).read()
    m = re.search(r'\{(.*?)\};', t, re.S)
    b = bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', m.group(1)))
    return t[:m.start(1)], t[m.end(0):], b

def vendor_bytes(b):
    """Return f(addr, n) -> bytes of the blob's download image at addr (None if not written by the blob)."""
    vl = b[0]; p = vl + 2; hi = 0; mem = {}
    while True:
        n = b[p]; a = (b[p + 1] << 8) | b[p + 2]; ty = b[p + 3]; d = b[p + 4:p + 4 + n]; p += 4 + n
        if n == 0: break
        if ty == 4: hi = (d[0] << 8) | d[1]
        elif ty == 0:
            for i, x in enumerate(d): mem[(hi << 16) + a + i] = x
    def f(addr, n):
        if any(addr + i not in mem for i in range(n)): return None
        return bytes(mem[addr + i] for i in range(n))
    return f

def records(writes):
    ws = sorted(writes.items(), key=lambda kv: (kv[0] in (0x310204, 0x310208), kv[0]))   # enable bitmaps last
    runs = []
    for a, v in ws:
        w = struct.pack('<I', v)
        if runs and runs[-1][0] + len(runs[-1][1]) == a and len(runs[-1][1]) < int(os.environ.get('BAKE_REC', '128')) and a not in (0x310204, 0x310208): runs[-1][1] += w
        else: runs.append([a, bytearray(w)])
    out, hi = [], None
    for a, d in runs:
        if a >> 16 != hi:
            hi = a >> 16; out.append(bytes([2, 0, 0, 4]) + struct.pack('>H', hi))
        out.append(bytes([len(d), (a >> 8) & 0xff, a & 0xff, 0]) + bytes(d))
    return out

def main():
    ap = argparse.ArgumentParser(); ap.add_argument('--in', dest='inp', required=True)
    ap.add_argument('--writes', required=True); ap.add_argument('--out', required=True)
    ap.add_argument('--mode', choices=['direct', 'installer'], default='installer',
                    help='installer (default): add a boot-time installer that performs the writes inside the core; '
                         'direct: append the raw register writes as records (diagnostic only: the ROM wipes them at core start)')
    ap.add_argument('--toolchain', default=None, help='directory containing arm-none-eabi-as/ld/objcopy (default: from PATH)')
    ap.add_argument('--canary', action='store_true', help='also write canary words at candidate patch-RAM locations (diagnostic)')
    ap.add_argument('--fill', help='diagnostic: fill START:END (hex) with words equal to their own address')
    a = ap.parse_args()
    if a.toolchain:
        import boot_installer; boot_installer.TC = a.toolchain.rstrip('/') + '/'
    pre, post, b = parse(a.inp)
    vl = b[0]
    if b[vl] != 0 or b[-4:] != bytes([0, 0, 0, 1]): sys.exit('bake: unexpected blob layout (version string / EOF record)')
    writes = {}
    for line in open(a.writes):
        if line.strip(): x, y = line.split(); writes[int(x, 16)] = int(y, 16)
    if not writes: sys.exit('bake: no writes')
    if a.mode == 'installer':
        import boot_installer as bi
        vend = vendor_bytes(b)
        want = bytes.fromhex('bde87040') + bytes.fromhex('00f0bcbc')            # pop {r4,r5,r6,lr}; b.w 0xd0c44  (vendor slot-17 stub)
        if vend(0xD02C4, 8) != want: sys.exit('bake: vendor stub at 0xD02C4 differs from the expected pico-sdk 2.1.1 blob; refusing')
        if vend(bi.INST_ADDR, 4) not in (None, b'\0\0\0\0'): sys.exit('bake: installer address range is already used by the blob')
        code, table = bi.assemble(sorted(writes.items(), key=lambda kv: (kv[0] in (0x310204, 0x310208), 0)))
        code += b'\0' * (-len(code) % 4)
        writes = {bi.INST_ADDR + i: struct.unpack('<I', code[i:i + 4])[0] for i in range(0, len(code), 4)}
        writes.update({bi.TABLE_ADDR + i: struct.unpack('<I', table[i:i + 4])[0] for i in range(0, len(table), 4)})
        writes[0xD02C8] = struct.unpack('<I', bi.b_w(0xD02C8, bi.INST_ADDR))[0]     # vendor stub now detours through our installer
        if a.fill:
            f0, f1 = (int(x, 16) for x in a.fill.split(':'))
            for fa in range(f0, f1, 4): writes[fa] = fa
        if a.canary:
            for ca in (0xD0E00, 0xD1000, 0xD2000, 0xD3000, 0xD4000, 0xD5000, 0xD5800, 0xD5F00, 0xD6000): writes[ca] = 0xCA000000 | (ca >> 4)
    if a.mode == 'installer':
        late = {0xD02C8: writes.pop(0xD02C8)}                 # must come after the vendor record that writes it
        recs_front, recs_late = records(writes), records(late)
        hdr = vl + 2                                          # version string (len byte + string) + record-count byte
        body = b[:hdr] + b''.join(recs_front) + b[hdr:-4] + b''.join(recs_late) + b[-4:]
        recs = recs_front + recs_late
    else:
        recs = records(writes)
        body = b[:-4] + b''.join(recs) + b[-4:]
    body = bytearray(body); body[vl + 1] = (body[vl + 1] + len(recs)) & 0xff     # record-count byte (informational)
    lines = ['  ' + ' '.join('0x%02x,' % c for c in body[i:i + 12]) for i in range(0, len(body), 12)]
    lines[-1] = lines[-1].rstrip(',')
    post = re.sub(r'(cyw43_btfw_43439_len\s*=\s*)\d+', lambda m: m.group(1) + str(len(body)), post)
    open(a.out, 'w').write(pre + '\n' + '\n'.join(lines) + '\n};' + post)
    print('baked %d writes in %d records; blob %d -> %d bytes' % (len(writes), len(recs), len(b), len(body)))

if __name__ == '__main__': main()
