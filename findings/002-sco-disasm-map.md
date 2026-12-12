# Finding 002 — SCO disassembly map (ROM 0x0-0x70000) + crash-forensic plan

Source: desk disasm of dumps/bt_rom_000000_070000.bin (arm-none-eabi-objdump -b binary
-marm -Mforce-thumb -D; listing at scratchpad/rom.dis). THUMB. Addresses = BT-core ROM.
Chip tag "4343A2", build "Apr 24 2020 19:27:54", "Copyright (c) Broadcom Corp. 2012".

## Watchdog + fault path (how the "crash" manifests)
- WDT register: **0x329000**. wdt_set(r0) @ 0x5e30 (str r0,[0x329000]).
- Forced WDT reset @ 0x5ed6: stores 2 to 0x329000 then spins `b .`. Callers 0x179ba, 0x5af1c.
  Fatal-code calls before it: 0x1017e(5,1) @0x179b4 ; 0x1017e(0x13,r4) @0x5af16.
- Fault vectors (HardFault 0x2EF, MemManage 0x2F5, BusFault 0x2FB, UsageFault 0x301) all
  -> shared stub @ **0x2c0** -> crash dumper @ **0x9268** -> spins `b .` (WDT then fires).
- **CRASH DUMPER 0x9268 saves the stacked frame (PC/LR/regs) into a RAM struct around
  0x204158 (+0x90 and nearby); sets bit8 of [0x20222C+8]; then wdt_set(0x249F00).**
  => After a SCO-induced fault, the faulting PC/LR is READABLE at ~0x204158. This is the
  fastest route to the crash site. (Needs a live SCO attempt to populate it — see plan.)
- Assert helper 0x9368(r0): dumps via 0x9268, spins if r0!=0. Callers 0x11b36, 0x12f28.

## HCI command dispatch chain
- Front end @ 0x6cf60: opcode at msg+9; OGF=op>>10, OCF=op&0x3FF; lookup via fn-ptr [0x203a34];
  calls handler `blx r3` @ 0x6d050 (r0=msg, r1=&status, r2=params). Unknown cmd -> error 1.
  Pre-hook fn-ptr [0x203a38] (installed by 0x6d294). [0x203a34]/[0x203a38] set via RAM-init.
- OGF switch @ 0x6d086 (OGF 1/2/3/4/5/6/8/0x3F); OGF1 -> 0x6d2a8.
- OGF1 table @ 0x6d2a8: OCF 1..32 -> [0x8883C + 8*(OCF-1)]; OCF 0x28..0x46 -> [0x8893C + 8*(OCF-0x28)].
  Each entry {u32 handler, u32 paramlen}. **These tables are in the TAIL (need 0x70000-0x90000).**
  SCO entries: Setup_Sync 0x28 @0x8893C ; Accept 0x29 @0x88944 ; Reject 0x2A @0x8894C ;
  Enh_Setup 0x3D @0x889E4 ; Enh_Accept 0x3E @0x889EC.

## SCO/eSCO candidate functions (confidence)
- 0x14342 (HIGH SCO) — Setup/Accept Sync worker; @0x14354 `subs r7, opcode, #0x428` selects Setup vs Accept; conn via 0xf4a6(handle,3).
- 0x14434 (MED) — Enhanced-setup sibling (flag compare caveat: looks like 0x407 not 0x43E; verify).
- 0x41bbe (HIGH) — event builder: r3!=0 -> evt 0x03 Connection_Complete (SCO); else evt 0x2C
  Synchronous_Connection_Complete len17 (handle conn+0xD2, bdaddr, linktype, tx interval, retx
  window, rx/tx pkt len, air mode). Callers 0x3c440, 0x3c56c, 0x3d694.
- 0x41cb2 (MED) — evt 0x2D Synchronous_Connection_Changed.
- 0x3c61a (HIGH) — LMP eSCO_link_req builder (escape 0xFE + ext opcode 0x0C) when conn+0xD0 bit 0x4000.
- 0x396b4 / 0x397c0 (MED) — negotiate sco/esco params; called from 0x14342 / 0x14434; return status to 0x41bbe.
- 0x29280 (LOW) — opcode-class helper; cmp #0x428 @0x292da.
- HCI event alloc 0x411e4(len,evt,plen) -> 0x1797a; type word 0x7041; send 0x40e52.

## Connection struct (stride 0x150)
+0xD0 flags (bit 0x4000 = eSCO/SCO) ; +0xD2 handle ; +0xE4 bitfield (ubfx 8:5 pkt type, 23:1 legacy) ;
+0xB8..0xBF eSCO params ; +0xC3 air mode ; +0xA3 bit4 flag ; +0x134..0x14C zeroed on teardown.
CONNECTION_MAX 11, stride 0x150.

## Crash site: NOT located yet. PLAN (needs a live SCO trigger)
1. Reproduce: the crash needs an actual SCO/eSCO setup (ACL to a headset, then Setup_Sync).
   Our minimal harness cannot do HFP; reproduction needs a full HFP firmware + a headset
   -> SUPERVISED hardware session (with a real headset), not unattended.
2. After the crash, backplane-READ ~0x204158 (+0x90 and nearby) for the saved PC/LR.
3. Map PC into 0x14342 and callees (0x396b4/0x397c0/0x41bbe/0x3c61a). That is the fix target.

## Still needed from the tail 0x70000-0x90000
OGF1 tables 0x88834-0x88A00 (real SCO handler addresses), lmulp_sendLcp 0x8389A, lib routines
(0x8216a memcpy-ish, 0x81d54 64-bit divide), LMP opcode dispatch, and RAM-init for [0x203a34].
