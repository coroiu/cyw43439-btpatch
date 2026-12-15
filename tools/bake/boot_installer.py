#!/usr/bin/env python3
"""Assemble the in-core 'boot installer' (detour + installer + write table) placed at INST_ADDR in BT patch RAM.
The ROM applies the vendor's own patches itself and one of them (slot 17, ROM 0xB4AE) runs vendor code that we
redirect through `detour`, which calls `install` (idempotent: returns at once if our slots are enabled) and then
continues to the original vendor target. Markers at MARK_ADDR: +0 entered, +4 done."""
import os, subprocess, tempfile
INST_ADDR = 0xD0D00
TABLE_ADDR = 0xD2000          # the write table lives apart: 0xD0E00-0xD1FFF is clobbered during boot (measured)
MARK_ADDR = 0xD6CF0
VENDOR_RESUME = 0xD0C45        # original `b.w 0xd0c44` target (thumb)
TC = ''          # prefix dir for the arm-none-eabi tools ('' = use PATH); set by bake_btfw.py --toolchain

def assemble(writes, enable_mask_word1=0x27980000):
    n = len(writes)
    src = f"""
    .syntax unified
    .thumb
    .global detour
detour:
    push {{r0-r3, lr}}
    bl install
    pop {{r0-r3, lr}}
    ldr ip, =0x{VENDOR_RESUME:x}
    bx ip
    .ltorg
    .balign 4
install:
    push {{r4, r5, lr}}
    ldr r0, =0x{MARK_ADDR+24:x}
    ldr r1, [r0]
    adds r1, #1
    str r1, [r0]
    ldr r0, =0x310208
    ldr r1, [r0]
    ldr r2, =0x{enable_mask_word1:x}
    ands r1, r2
    cmp r1, r2
    beq 9f
    ldr r0, =0x{MARK_ADDR:x}
    ldr r1, =0xC0DE0001
    str r1, [r0]
    ldr r4, =0x{TABLE_ADDR:x}
    ldr r5, [r4]
    adds r4, #4
    ldr ip, =0x{MARK_ADDR:x}
1:  ldr r0, [r4], #4
    ldr r1, [r4], #4
    str r1, [r0]
    subs r5, #1
    bne 1b
    ldr r0, =0x{MARK_ADDR:x}
    ldr r1, =0xC0DE0002
    str r1, [r0, #4]
9:  pop {{r4, r5, pc}}
    .ltorg
"""
    d = tempfile.mkdtemp(); s = os.path.join(d, 'i.S'); o = os.path.join(d, 'i.o'); e = os.path.join(d, 'i.elf'); b = os.path.join(d, 'i.bin')
    open(s, 'w').write(src)
    subprocess.check_call([TC + 'arm-none-eabi-as', '-mcpu=cortex-m4', '-o', o, s])
    subprocess.check_call([TC + 'arm-none-eabi-ld', f'-Ttext=0x{INST_ADDR:x}', '-e', 'detour', '-o', e, o])
    subprocess.check_call([TC + 'arm-none-eabi-objcopy', '-O', 'binary', e, b])
    code = open(b, 'rb').read()
    import struct
    table = struct.pack('<I', n) + b''.join(struct.pack('<II', a, v) for a, v in writes)
    return code, table

def b_w(site, target):
    """Thumb-2 B.W encoding (little-endian 4 bytes) from `site` to `target`."""
    off = target - (site + 4)
    S = 1 if off < 0 else 0
    imm = off & 0x1FFFFFF
    I1 = (imm >> 23) & 1; I2 = (imm >> 22) & 1
    J1 = (1 - (I1 ^ S)) & 1; J2 = (1 - (I2 ^ S)) & 1
    hw1 = 0xF000 | (S << 10) | ((imm >> 12) & 0x3FF)
    hw2 = 0x9000 | (J1 << 13) | (J2 << 11) | ((imm >> 1) & 0x7FF)
    return bytes([hw1 & 0xFF, hw1 >> 8, hw2 & 0xFF, hw2 >> 8])
