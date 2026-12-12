# Finding 004 - fault/stuck-CPU capture stub (design + install plan)

Original code (written by us). Assembled with arm-none-eabi-as (cortex-m3 thumb); source kept in the
scratchpad (capture_stub.S). Analysis only - not run on hardware.

## 1. Facts from ROM reset-init
- VTOR is set to 0 (init function near 0x84298 writes 0 to 0xE000ED08): vectors are the ROM table at 0.
  Not relocated to RAM, so RAM vector writes do not apply; use patchram on the handler code.
- Vector words (value | thumb): NMI(0x08)=0x2B5, HardFault(0x0C)=0x2EF, MemManage(0x10)=0x2F5,
  BusFault(0x14)=0x2FB, UsageFault(0x18)=0x301. Each entry is two NOPs then a short branch to the
  shared stub 0x2C0 (crash dumper 0x9268), except NMI which goes 0x2B4 -> 0x306 -> 0x5EE8 -> 0x2C0.
- Watchdog bark = NMI. The stacked PC in the NMI frame is where the CPU was stuck.

## 2. Memory layout (zero in the idle dump: run 0x211D80..0x212C0B)
Scratch/data 0x212000..0x212168, code 0x212400..0x212510 (272 bytes). Pre-zero the scratch area.
| off | content |
|-----|---------|
| +0x00 | magic 0xC4F70001, written LAST (first capture wins; later entries just park) |
| +0x04 | tag 1=NMI 2=HardFault 3=MemManage 4=BusFault 5=UsageFault 6=0x5ED6 forced reset |
| +0x08 | EXC_RETURN (tag 6: caller LR of 0x5ED6) |
| +0x0C | SP in the handler |
| +0x10 | pointer to the exception frame (MSP/PSP; tag 6: SP) |
| +0x14..0x33 | frame R0,R1,R2,R3,R12,LR,PC (+0x2C),xPSR (+0x30) |
| +0x34 CFSR, +0x38 HFSR, +0x3C MMFAR, +0x40 BFAR, +0x44 ICSR, +0x48 SHCSR, +0x4C DFSR, +0x50 AFSR |
| +0x54 [0x329000], +0x58 [0x329008] (WDT) |
| +0x64 capture count |
| +0x68..0x167 | 64 words copied from the frame pointer (scan these for ROM return addresses 0..0x8FFFF) |
After capture the stub PARKS in a loop that keeps writing 0x2DC6C00 to 0x329000 (the same value the
ROM kicker uses), so the chip stays frozen instead of resetting and the host can read the scratch.
(For a pure 'do not touch the WDT' variant replace the kick loop with `b .`; the chip then resets
~0.5-1 s later, but the scratch RAM should survive the reset.)

## 3. Code bytes (load at 0x212400, little-endian as stored; 272 bytes)
```
212400 01 20 00 f0 2d b8 00 bf af f3 00 80 af f3 00 80
212410 02 20 00 f0 25 b8 00 bf af f3 00 80 af f3 00 80
212420 03 20 00 f0 1d b8 00 bf af f3 00 80 af f3 00 80
212430 04 20 00 f0 15 b8 00 bf af f3 00 80 af f3 00 80
212440 05 20 00 f0 0d b8 00 bf af f3 00 80 af f3 00 80
212450 06 20 00 f0 05 b8 00 bf af f3 00 80 af f3 00 80
212460 72 b6 26 49 0a 68 26 4b 9a 42 42 d0 48 60 72 46
212470 8a 60 6a 46 ca 60 06 28 07 d0 1e f0 04 0f 14 bf
212480 ef f3 09 83 ef f3 08 83 00 e0 6b 46 0b 61 1c 46
212490 11 f1 14 05 08 26 54 f8 04 0b 45 f8 04 0b 01 3e
2124a0 f9 d1 1c 46 01 f1 68 05 40 26 54 f8 04 0b 45 f8
2124b0 04 0b 01 3e f9 d1 13 4a 10 68 48 63 50 68 88 63
2124c0 d0 68 c8 63 10 69 08 64 90 68 c8 64 50 69 08 65
2124d0 24 3a 10 68 48 64 10 6a 88 64 0b 4a 10 68 48 65
2124e0 90 68 88 65 48 6e 01 30 48 66 bf f3 4f 8f 04 48
2124f0 08 60 05 4a 05 48 10 60 fd e7 00 00 00 20 21 00
212500 01 00 f7 c4 28 ed 00 e0 00 90 32 00 00 6c dc 02
```
Trampolines are 16 bytes apart: 0x212400 NMI, 0x212410 HF, 0x212420 MM, 0x212430 BF, 0x212440 UF,
0x212450 forced-reset; common code at 0x212460.

## 4. Install plan (finding 001 mechanism; slots 20-26 are free, vendor uses 1-19)
Steps: (1) write the zeroed scratch 0x212000..0x212170; (2) write the stub bytes to 0x212400;
(3) for each slot write value dword, then target word, then set the enable bits (bitmap dword 0 at
0x310204: currently 0x000FFFFE -> 0x07FFFFFE).
| slot | ROM dword | original | value dword @0xD0000+4s | target word @0x310000+4s |
|------|-----------|----------|--------------------------|---------------------------|
| 20 | 0x2B4 (NMI entry) | 00bf 00bf | 0xB8A4F212 | 0x000000AD |
| 21 | 0x2F0 (HardFault) | 00bf e5e7 | 0xB88EF212 | 0x000000BC |
| 22 | 0x2F4 (MemManage) | 00bf 00bf | 0xB894F212 | 0x000000BD |
| 23 | 0x2FC (BusFault) | 00bf dfe7 | 0xB898F212 | 0x000000BF |
| 24 | 0x300 (UsageFault) | 00bf 00bf | 0xB89EF212 | 0x000000C0 |
| 25 | 0x5ED4 (forced reset, 1st half) | 7047 1748 | 0xF20C4770 | 0x000017B5 |
| 26 | 0x5ED8 (forced reset, 2nd half) | 0021 8160 | 0x6081BABB | 0x000017B6 |
Each value dword is a `b.w` into the trampoline; slots 25+26 together form one `b.w` at 0x5ED6 (the
`bx lr` at 0x5ED4 is preserved). The NMI/fault slots patch instruction fetches at the entry points
(the vectors themselves stay untouched, so this does not depend on patchram intercepting vector reads).
Minimum useful install: slot 20 only (NMI) - it already captures the stuck PC for a watchdog bark.
Add 21-24 for real faults and 25-26 for the forced-reset callers (0x179ba, 0x5af1c).

## 5. Risks / unknowns
- RAM 0x212000-0x212510 is unused in the idle dump but not proven free at runtime; if the heap
  grows over it (allocation top moves down from 0x210000, so unlikely) pick another zero run.
- Whether code at 0x2xxxxx executes: this core's RAM at 0x200000 is in the Code region, so it should.
- The stub assumes MSP/PSP stack is valid RAM; a corrupt SP would fault again (captures only the first).
- Reading SCB/WDT registers from the stub is only possible on the core (not over the backplane).

## 6. Vendor-slot decode (does our format match a working patch?)  - answer: YES, identical
From dumps/patchram_target_bitmap.bin + patchram_value_table.bin (active bitmap 0x000FFFFE = slots 1-19):
- Target word = ROM address >> 2 for every active slot (e.g. slot 2: 0x1C4BB -> 0x712EC; slot 19: 0xBEE -> 0x2FB8).
  All patched addresses are 4-byte aligned. Inactive slots read 0x3FFFF.
- Value dword = a Thumb-2 `b.w` into the patch RAM window for slots 2-19 (e.g. slot 2 0xBF88F05E = b.w 0xD0200,
  slot 5 = b.w 0xD0210, slot 16 = b.w 0xD0C10, all destinations in 0xD0200..0xD0C10). Slot 1 is a plain
  two-instruction replacement (not a branch). Byte order = LE dword of the two halfwords, identical to
  how our slots 20-26 were encoded (e.g. 0xB8A4F212 = f212 b8a4).
- The ROM dump read through the backplane shows these patched dwords at the vendor addresses, i.e. the
  backplane sees patched ROM (so the dump is not pristine at those 19 addresses).
- Enable bitmap at 0x310204 (word 0x310200 reads 0): slot s = bit s%32 of dword s/32 at 0x310204. Slots 1-19 = 0xFFFFE.
- Differences vs ours: (1) vendor code lives in 0xD0200.. patch RAM, ours at 0x2124xx. Branch range is fine
  (b.w +-16 MB). Patch RAM 0xD0200-0xD7FFF is fully occupied in the dump, so a separate window is needed;
  RAM 0x200000+ is in this core's Code region and should execute (not proven). (2) the value-table slots
  20+ contain nonzero leftovers, harmless. No malformation found in slots 20-26.

## 7. Control hook: Read_RSSI breadcrumb (single slot)
Read_RSSI = OGF 5 -> OGF switch 0x6d086 (case 5 -> 0x6d19c -> 0x6d1c4) -> tail `b.w 0x7d218` at 0x6d1f4. 0x7d218 is
the OGF5 handler lookup (r2 = OCF, r1 = out ptr); every OGF-5 command, incl. Read_RSSI (OCF 5), executes it.
Its first dword is `cbz r2,0x7d232 ; cmp r2,#0xc` (PC-relative cbz, so the stub re-implements it).
Stub (load at 0x212180, 32 bytes), clobbers only IP/R3 (not used by 0x7d218):
```
212180: df f8 14 c0  05 4b  cc f8 00 30  00 2a  01 d1  6b f6 50 b8  0c 2a  6b f6 42 b8
212198: 00 21 21 00  ef be fe ca
```
= ldr ip,=0x212100; ldr r3,=0xCAFEBEEF; str r3,[ip]; cmp r2,#0; bne +; b.w 0x7d232; cmp r2,#0xc; b.w 0x7d21c.
Install (slot 20 shown; any free slot s works): value dword 0xBFB2F194 at 0xD0000+4s (0xD0050); target word 0x0001F486
at 0x310000+4s (0x310050); set bit s of 0x310204 (0x000FFFFE -> 0x001FFFFE). Pre-zero 0x212100, write the stub first.
Expected: after one Read_RSSI, [0x212100]=0xCAFEBEEF and Read_RSSI returns status 0.
