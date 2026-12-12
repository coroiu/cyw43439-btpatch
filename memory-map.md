# CYW43439 BT core memory map (as learned)

Access is via the SDIO backplane: host address = 0x19000000 + <BT core address>.
All addresses below are BT-CORE addresses (drop the 0x19000000 when reasoning about
the ARM map; add it when calling cyw43_ll_*_backplane_mem).

Working hypothesis: the 43439 BT core == sibling of BCM43430A1 (InternalBlue
fw_0x2209.py). CONFIRM/REFINE as we dump more.

| BT addr range        | What | Evidence | Confidence |
|----------------------|------|----------|-----------|
| 0x00000000           | ROM vector table. SP=0x00200400, reset=0x1DD (Thumb) | backplane dump | HIGH |
| 0x00000000-0x00090000| ROM (per 43430 map) | InternalBlue fw_0x2209 | MED (not yet dumped past 0x1000) |
| 0x000D0000-0x000D8000| RAM (patch/downloaded code region per 43430) | InternalBlue; blob wrote 0xD0200+ | MED |
| ~0x000D0200          | start of blob's downloaded CODE records | blob decode | MED |
| 0x00200000-0x0021FFFF| RAM (stack @ top: SP 0x00200400 is HERE) | backplane dump + 43430 map | HIGH |
| 0x0021E000-0x0021FC22| blob CONFIG records (BRCMcfgS @ 0x21E000, BRCMcfgD per blob) | blob decode + backplane read | HIGH |
| 0x0021E000           | "BRCMcfgS" 42 52 43 4D 63 66 67 53, then 00 00 00 00 32 00 00 00 | backplane dump | HIGH |
| 0x0021E026-0x0021E03E| 25-byte zero run (used as safe scratch) | backplane dump | HIGH |

## From InternalBlue fw_0x2209.py (BCM43430A1) — TO VERIFY against our dumps
- ROM: 0x0 - 0x90000
- RAM: 0xD0000 - 0xD8000 and 0x200000 - 0x21FFFF
- Commented-out / risky ROM in 43430: 0x260000-0x268000 ("might crash, issue 14"),
  0xE0000-0x1F0000, 0x280000-0x2A0000. Treat as DANGEROUS until proven on 43439.
- PATCHRAM slot table base + slot count: NOT yet extracted. This is Q-hook. Pull the
  PATCHRAM_* / patch-table definitions from fw_0x2209.py and locate them in our dump.

## Patch-table / ROM->RAM hook mechanism (Broadcom patchram) — UNKNOWN, Q-hook
Broadcom parts redirect ROM addresses to patch RAM via a slot table (target-address
registers + enable bits + a patch-RAM code area). Need: base address of the slot
table, number of slots, slot stride, and whether we can install a slot entry by a
pure backplane write (no HCI). If yes -> Route A works.

## PATCHRAM slot table (finding 001; BCM43430A1, matches our chip) — Route A targets
| BT addr | What |
|---------|------|
| 0x310000..0x3101FF | patchram TARGET table, 128 slots x4B, entry=(romAddr>>2) |
| 0x310204..0x310213 | patchram ENABLE bitmap, 128 bits (4 dwords) |
| 0x000D0000..0x000D01FF | patchram VALUE table, 128 x4B (in RAM 0xD0000-0xD8000) |
| 0x0008389A | lmulp_sendLcp (only named ROM fn) |
| 0x0021A000 | free-RAM-for-snippets hint (UNVERIFIED) |
Install a slot = 3 backplane writes (value, target, enable-bit); NO HCI. Each slot = 1
ROM dword in 0x0-0x8FFFF. See findings/001.

## ROM code map (finding 002) — watchdog / fault / HCI / SCO
| Addr | Role |
|------|------|
| 0x329000 | WATCHDOG register (str 2 = reset) |
| 0x5e30 | wdt_set(r0) ; 0x5ed6 forced WDT reset (spin) |
| 0x2c0 | shared fault stub -> 0x9268 crash dumper |
| 0x9268 | crash dumper: saves stacked PC/LR to RAM ~0x204158(+0x90) then WDT |
| ~0x204158 | RAM crash-dump struct (READ after a SCO crash for the fault PC) |
| 0x6cf60 | HCI cmd front end (fn-ptr lookup [0x203a34]) |
| 0x6d086 / 0x6d2a8 | OGF switch / OGF1 table |
| 0x8893C..0x889EC | SCO cmd table entries (Setup/Accept/Enh) — IN TAIL |
| 0x14342 | Setup/Accept Sync worker (keys on 0x428) |
| 0x14434 | Enhanced-setup sibling |
| 0x41bbe | builds evt 0x2C Synchronous_Connection_Complete / evt 0x03 |
| 0x3c61a | LMP eSCO_link_req builder (conn+0xD0 bit 0x4000) |
| 0x396b4 / 0x397c0 | negotiate sco/esco params |

## LIVE patchram state on OUR chip (2026-12-11) — Route A CONFIRMED observed
Enable bitmap @0x310204 = 0x000FFFFE (LE feff0f00) -> slots 1-19 ENABLED (19 stock vendor
patches); slot 0 + slots 20-127 FREE. Target table @0x310000 (val<<2 = romAddr):
  s0=0xFFFFC (inactive default, disabled)  s1->0x8D14  s2->0x712EC  s3->0x732D8
  s4->0x4B58C  s5->0x443D4  s6->0x4652C  s7->0x4A2EC  (s8-19 active too; full table in
  dumps/patchram_target_bitmap.bin). Matches finding 001 exactly (inactive default 0xFFFFC,
  LE bitmap, slot=bit). => The hook table is real and in active use on our silicon; we have
  >=108 free slots. Full ROM (0x90000) + both RAM regions captured locally.
