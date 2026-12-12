# Finding 001 — Patchram hook mechanism (Route A viable on paper)

Source: InternalBlue BCM43430A1 def (fw/fw_0x2209.py) + core.py patchRom(), fetched
in full 2026-12-11. Our chip matches this map (ROM@0x0 vector table verified). All
addresses are BT-core addresses (backplane host addr = 0x19000000 + addr).

## The patchram slot table (BCM43430A1)
- PATCHRAM_TARGET_TABLE_ADDRESS  = 0x310000   (128 slots x 4B -> 0x310000..0x3101FF)
- PATCHRAM_VALUE_TABLE_ADDRESS   = 0xD0000    (128 x 4B; inside RAM 0xD0000-0xD8000)
- PATCHRAM_ENABLED_BITMAP_ADDRESS= 0x310204   (128 bits = 4 dwords, 0x310204..0x310213)
- PATCHRAM_NUMBER_OF_SLOTS = 128 ; stride 4 ; PATCHRAM_ALIGNED = False (plain reads OK)

## How one slot works
- Each slot patches exactly ONE 4-byte-aligned ROM dword in 0x0-0x8FFFF.
- Target entry = (romAddr >> 2) as LE u32 at 0x310000 + 4*slot.
- Value entry  = replacement 4 bytes at 0xD0000 + 4*slot.
- Enable: set bit (slot%32) of bitmap dword (slot//32) at 0x310204 + 4*(slot//32).
- Inactive-slot default target = 0xFFFFC>>2.

## Install sequence (core.py patchRom) — PURE MEMORY WRITES, NO HCI Launch_RAM
  1. write value  -> 0xD0000 + 4*slot
  2. write target -> 0x310000 + 4*slot   ((addr>>2) LE)
  3. read-modify-write the bitmap dword at 0x310204 + 4*(slot//32), setting bit slot%32
Disable = clear the bit (rewrite bitmap dword), then write target = 0xFFFFC>>2.
InternalBlue does NO cache flush / sync after. writeMem is only an HCI transport in IB;
for us the identical three writes are BACKPLANE writes (already proven to stick).

## To redirect EXECUTION (the real SCO fix)
A slot only swaps one dword. A code redirect = replace the ROM instruction word(s) at
the hook point with a branch into RAM, and place the patch code in RAM. Thumb-bit /
alignment caveat not covered by the source. Free RAM hint for snippets: 0x21A000
(UNVERIFIED). sendLcp asm shows Thumb calling convention (push {r4,lr}; r0..r2 args;
pop {r4,pc}).

## OPEN sub-points (verify on OUR board)
- Bitmap bit order is INFERRED (LE dword, slot s at bit s%32) — read live bitmap to confirm.
- Whether the chip firmware also tracks slots in some RAM struct (unknown).
- Whether a data read of a patched ROM addr reflects the patch (front-ended) or only
  instruction fetch does — decides how we verify non-destructively.

## No SCO symbols in the 43430 def
Only named ROM fn is lmulp_sendLcp @ 0x8389A. SCO/eSCO/sync-connection crash site must
come from OUR disassembly. Other addrs: DEVICE_NAME 0x20401C, BD_ADDR 0x201C64,
CONNECTION_MAX 11, CONNECTION_STRUCT_LENGTH 0x150, SENDLCP_CODE_BASE 0x21A000.

## Readable memory sections (IB SECTIONS) + danger
ROM 0x0-0x90000; RAM 0xD0000-0xD8000; RAM 0x200000-0x21FFFF; MMIO-ish 0x318000-0x320000,
0x324000-0x360000, small windows 0x362000/0x363000/0x600000/0x640000/0x650000 (aligned).
Patchram 0x310000 region reads fine despite not being in SECTIONS. CRASH-PRONE:
0x260000-0x268000 ("might crash, issue 14"). Commented-out (avoid): 0xE0000-0x1F0000,
0x280000-0x2A0000, 0x680000-0x800000.
