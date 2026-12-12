# 006 - BT-core hardware watchdog (0x329000) decode

Static RE of dumps/bt_rom_full.bin (base 0, Thumb-2). No hardware access. Confidence tags: [CODE] read directly from ROM, [INFER] inferred.

## 1. The 0x329000 block (only 6 ROM literal refs: 0x5e30, 0x5e38, 0x5e94, 0x5eca, 0x5ed6, 0x5f7fe)

| reg | role | evidence |
|---|---|---|
| +0x00 | count/reload value, write-only as far as the ROM goes (no read of +0 anywhere) | wdt_set 0x5e30 is `str r0,[0x329000]`; used with 0x9896800, 0x2DC6C00, 0x249F00, and 2 (forced reset) [CODE] |
| +0x08 | enable/control. 0 = off. 1 = running. 3 = armed during setup. Kicker 0x5e94 and 0x5eca read it as a boolean (nonzero = on) | [CODE] |
| +0x0C | mode/aux. Init writes 1; forced-reset 0x5ed6 writes 0 before arming | [CODE]; exact meaning [INFER] (likely reset-vs-interrupt select) |

Init 0x5e36(arg): `[+8]=0`; if `[0x320180]` bit2 set OR arg==0 -> `[+8]=0`, return (disabled). Else set `[0x3200C4] |= 0x1000`, wdt_set(0x9896800 = 160e6), `[+0xC]=1`, `[+8]=3`, then if `[0x2025bc+0x10]` bit4 clear -> `[+8]=1` and tail-call 0xdb6(0x15).
So **0x5e36(0) is the vendor "disable watchdog" call**: it is wrapped by 0x5ac (`cpsid i; 0x5e36(0)`), called from 0x8160, 0x818a, 0x81d0, 0x43c06, 0x5f7fa. The 0x5f7fe site writes `[+8]=0` directly.
0x5e36(1) callers: 0x50ba/0x50c8 (inside 0x507a, then wdt_set(0x2DC6C00) and spin = deliberate reset), 0x12f0e (VSC-ish path, then wdt_set(2) and spin), 0x832c8 (normal boot, after 0x830be).

Periodic reload: 0x5e90 writes 0x2DC6C00 (48e6). The software kicker 0x5e94 (timer 0x203eb0, 0.5 s) calls it only while `[+8]!=0`.
Forced reset 0x5ed6: `[+8]=0; [0]=2; [+0xC]=0; [+8]=3; spin` = tiny count 2 with enable -> immediate expiry.
Crash dumper 0x9268 ends with wdt_set(0x249F00 = 2.4e6) then spins.

Counts vs clock: 160e6 / 48e6 / 2.4e6. Coordinator's 43 ms is not any of these under a 24 MHz tick (they would be 6.7 s / 2 s / 100 ms). Either the counter tick is not 24 MHz (e.g. prescaled, or counts down in different units) or the 43 ms reset is NOT this block. Note 2.4e6 at 24 MHz = 100 ms, close to the observed ~100 ms stall after Setup_Sync. [INFER]

## 2. Second / faster watchdog?
Scanned every ldr-literal in the ROM that points at 0x300000..0x3FFFFF. Peripheral blocks touched: 0x318xxx (baseband), 0x319000, 0x31e900, 0x320000 (control; +0x64, +0x68, +0x88 (26 refs), +0xC4, +0x180, +0x1A8, +0x41C...), 0x321000/0x3215xx, 0x326000/0x326200/0x326Cxx, 0x327000 (59 refs) and 0x3271xx/0x3272xx, **0x329000 (WDT)**, 0x32a000 (15 refs), 0x330200, 0x333400, 0x351000/0x352xxx (PCM/I2S etc), 0x360xxx, 0x370xxx. Only 0x329000 has the watchdog usage pattern (reload/enable/kick/forced-reset). No second WDT register block found in the ROM. 0x32a000 and 0x326000/0x327000 are the unexamined candidates (timers/UART/GPIO-like); I did not decode them. The 0x2DC6C00 "kick" value only ever goes to 0x329000.
Not excluded: a hardware watchdog that is not ROM-programmed (set up by reset default) or one inside the SCO/PCM hardware that raises the core reset itself.

## 3. Hard-reset mechanism
No soft-reset/sysreset register write was found. Every ROM reset path funnels to wdt_set + `[+8]` enable (0x5ed6, 0x50c4/0x50ce spin, 0x12f14, 0x9364). Reset vector 0x1DD is re-entered by the watchdog only; no AIRCR (0xE000ED0C) write except one pool ref at 0x8d7c8 (no live caller seen; not on SCO path). Consistent with the hardware observation (no code runs).

## 4. THE DELIVERABLE
Disable: **BTWR 0x329008 <- 0x00000000** (no unlock sequence in the ROM; the vendor code does exactly this store, at 0x5f7fe and in 0x5e36's disabled path).
Belt and braces, same effect as vendor 0x5e36(0): optionally also clear bit 0x1000 of 0x3200C4 (`[0x3200C4] &= ~0x1000`, read-modify-write; set at arm time, purpose unverified; do it only if the first write alone does not stop the reset).
Side effect: the 0.5 s software kicker sees `[+8]==0` and stops rearming (harmless). Nothing in the ROM re-arms the block except the 0x5e36(1) callers above and the 0x5ed6/0x9268 crash paths, none of which run during normal operation.
Also useful as a control: BTWR 0x329000 <- 0x0FFFFFFF raises the reload (if reload semantic holds) to slow the reset instead.

Live counter: **no readable counter was found in ROM** (+0 is never read). Try BTRD 0x329000 anyway (may read the live down-counter or the last written value); read twice 50 ms apart: a changing value = live counter, and gives the tick rate. Also BTRD 0x329008 and 0x32900C to confirm enable (expect 1) and mode (expect 1). If +0 is constant at 0x2DC6C00 or 0, the kicker is the only thing keeping it alive: BTRD 0x329008 across the 0.5 s kick period shows nothing, so rely on the disable test instead.

## 5. Test plan
1. BTRD 0x329000/08/0C idle; record. 2. BTWR 0x329008 0. 3. BTRD 0x329008 (expect 0; if it reads back 1, the register is not plain RW or something re-arms: then write 0x329000 <- 0xFFFFFFFF as a fallback). 4. Run SCOGO. Expected: either no reset (SCO works / controller just stalled with RAM intact, so dump 0x2066CC conn array and 0x2048B0) or a stall with RAM intact.
5. If the reset still occurs with [+8]=0, the reset source is not this block: candidates are another peripheral reset in 0x320000 (+0x88, +0x64) or a baseband-hardware fault; ask for a BTRD sweep of 0x320000..0x3201FF before and after.
