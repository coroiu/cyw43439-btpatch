# 007 - SCO-setup stall candidates (static RE, no hardware)

Source: dumps/bt_rom_full.bin (base 0) plus vendor patch RAM dump. Confidence: [CODE] read from ROM, [INFER] inferred.
Method: direct-call + literal/table call graph from 0x14342, 0x6e024, 0x396b4, 0x3db1e (state machine), 0x3da46, 0x3c800 (478 functions), then every tight load/test/branch-back loop in that set, then manual read of each.

## 1. Result in one paragraph
Of all unbounded hardware waits in the ROM, exactly ONE is reachable on the SCO-setup path (state 0 / event 0 handler 0x3da46): the **sleep-wake handshake spin at 0xAEDC..0xAEE2**. Everything else I flagged earlier (0x318D00 doorbell, 0x671xx) is post-accept and NOT reachable from the setup roots even with table dispatch. This is a hypothesis from static reading, not proven.

## 2. THE STALL CANDIDATE: BT sleep/wake controller at 0x320000
Registers decoded from the sleep cluster 0xADBA..0xAEE8 and the NMI handler 0x5EEA [CODE]:
| reg | meaning |
|---|---|
| 0x320028 | sleep/wake control. Bit0 = handshake ack when set; bit3 = sleep-armed/blocked; bit10 (0x400) = "sleep disabled" (0xAE9C returns 0 at once if set). Writing **0x205** = wake request. Writing 4 = sleep request (0xADBA waits bit0 set) |
| 0x32002C | sleep timer / ticks-remaining counter (read until two reads agree) |
| 0x320050 | status. **Bit0 = core is in (or entering) low-power; HW clears it when the wake completes** |
| 0x3200C0/C4 | sleep irq status (write-1-clear) / mask (bit19, bit0 touched around sleep entry/exit) |

Function **0xAE9C(r0)** (the wake helper, only caller 0xB4E0 inside 0xB4AE):
1. `[0x320028] & 0x400` set -> return 0.
2. `[0x320050] & 1` clear -> return 2 (awake, nothing to do).
3. read 0x32002C until stable; if count > 2, or r0 != 0, or `[0x320028] & 1`, write 0x205 to 0x320028.
4. **`0xAEDC: ldr r0,[0x320050]; tst r0,#1; bne 0xAEDC`** - spin until HW clears bit0. No timeout, no counter. Return 1.
Exit condition: the wake handshake (HF clock/oscillator + sleep logic) must complete and clear 0x320050 bit0. If the clock request is never granted (e.g. the shared-chip PMU/HT clock side is not up, or the wake never completes), the CPU is wedged here forever. The NMI handler has the identical loop (0x5F1C..0x5F20) after writing 0x205.

How SCO setup reaches it [CODE]: state machine 0x3DB1E event 0 in state 0 -> 0x3DA46 -> 0x3CA84 (SCO packet-type/slot admission search) -> 0x2F46E -> **0xB4AE** (wake) -> 0xAE9C; the same 0x2F46E then reads the baseband clock (0xA1EC, base 0x318000) because slot admission needs the current native clock. 0xB4AE is a generic "make sure the core is awake" helper with ~100+ callers (all HCI paths that touch baseband), so it normally works; SCO is just the first place it is used while the controller is idle-asleep with the host link quiet [INFER]. The 0xB4AE -> 0xB310/0x9CA6 chain also has two "read pair until stable" loops (0x98BC.., 0x98FA..) on baseband counters 0x318084/88/228: they end when two reads match, so they only hang if the counter is free-running faster than the read pair, which is unlikely.

**The vendor patch hooks 0xB4AE itself** (patchram slot 17: dword at 0xB4B0 -> b.w 0xD02C4 -> 0xD0C44). The vendor replacement calls 0x4674, 0x85F58 (ROM), then `0xAE9C([0x2022B9? byte])`, then 0xB310 or the schedule call 0x173F4. So the vendor patch already rewrote the wake path, which fits "sleep/wake is where the vendor SCO bug lives".

## 3. Patch / probe options (reversible, patchram slots 20+ are free; the capture-stub slots 20-26 are used if installed)
Aligned ROM dwords (bytes shown little-endian as in ROM):
- **Stop the spin only (force-exit)**: dword 0xAEE0 = `01 0f fb d1` (second half of `tst.w r0,#1` + `bne 0xAEDC`). Replace with `01 0f 00 bf` (keep tst.w, bne -> NOP). target word 0xAEE0>>2 = 0x2BB8. Result: wake request is sent, no wait. Risk: core may run with clock still in transition.
- **Skip wake entirely**: dword 0xAE9C = `4f f4 48 13`; replace with `02 20 70 47` (movs r0,#2; bx lr; = "already awake"), target word 0x2BA7. If the core is genuinely asleep this just defers the problem; use only as a hypothesis test.
- **Do not allow sleep during the test** (no ROM patch, host-side): BTRD 0x320050 and 0x320028 at idle. If 0x320050 bit0 = 1 at idle the core is asleep when Setup_Sync arrives, supporting this hypothesis. If it reads 0 the wake spin is not entered (path 2 above returns 2) and this candidate is dead. Writing 0x320028 <- 0x205 before SCOGO then reading 0x320050 shows whether the wake handshake ever completes by itself (poll 5 times 5 ms apart); this is the cheapest decisive test.

## 4. Other spins, for completeness (none reachable from the setup roots by my graph)
| loop | register / condition | note |
|---|---|---|
| 0x671D6, 0x671F0, 0x6720A, 0x67224 (bit 0x10), 0x6723C, 0x67254 (0x20), 0x67274 (0x30) | 0x318D00 busy bits, no timeout | callers 0x3A66A, 0x3A6C6, 0x3AEA6, 0x3B45C via function-pointer table 0x8AC6C; the table is only entered after the packet-type/channel start (post-accept) |
| 0x3882C..0x38830 | 0x318D00/0x319000 busy mask | caller 0x3B984 |
| 0xA986..0xA98C (also 0xA944, 0xAAF4, 0xAB4C, 0xABCC, 0xAC12, 0xAC64) | 0x352424 bit 0x80000 (trace FIFO ack) | reachable via the event sender 0x40E52 (worker -> 0x41CB2 -> 0x40E52) but only if the HCI trace bits are on ([0x202518] & 0x20000 or r6 != 0); idle config has them off |
| 0x3212, 0x44E0, 0x1A0E6, 0x42458, 0x42726, 0x60544, 0x43EF0, 0x45264, 0x5B28A | 0x32041C b0, 0x36041C b3, 0x360420/24 (PCM/I2S-like), 0x318C40 b24, 0x319304 b16 | not reachable from SCO setup roots. 0x360420/24 and 0x45264 are the PCM-side waits; they would matter once audio starts, not for setup |
| 0x40DC0 | linked-list walk `[r1]` until null | pure software; can spin if the list is cyclic |
Vendor patch code (0xD0200..0xD0D00): no MMIO polling loop; touches 0x318000+0x1C/0x340/0x304/0x394, 0x3200xx; slot targets 0x36ED0, 0x375E4, 0x37FD4 (SCO region), 0x25B10, 0x4B58C, 0x4A2EC, 0x4652C, 0x443D4, 0x51918, 0x5FCB4, 0x682F0, 0x69994, 0x712EC, 0x72D78, 0xE7B8, 0x12070, 0xB4B0, 0x2FB8, 0x8D14.

## 5. Reset source (secondary)
- **0x32A000 = the scheduler tick timer, not a watchdog** [CODE]: +4 free-running counter (read), +8 control (written 0, 3, then 0xA3), +0x20 compare, +0x28/+0x2C second channel. Used only by the timer-list code at 0x6F64..0x7358 (list head 0x202008, the kicker 0x203EB0 uses it). No reset behaviour.
- **0x326000/0x326200/0x326C00/0x327000** = an indexed-RAM style block (index at +0xC4, data at +0xC8, 0xA0 entries; callers 0x14D00..0x15600, 0x53C90..0x57BAA). Looks like a modem/DSP coefficient or table RAM. Not a reset/clock-timeout controller as far as I read; I did not fully decode it.
- **No reset-on-timeout register with a host-clearable enable exists in ROM code** that I could find. The ~26 ms reset has no ROM-visible programming: 2^20 cycles at 40 MHz = 26.2 ms, so it is probably a hardware bus/clock-wake or core-stall watchdog with a fixed, non-programmable period. [INFER]
- The 0x320000+0xC4 mask bit 0x1000, set by the 0x329000 watchdog init, and 0x3200C0/C4 bit19 are the only plausible enable-like bits near the sleep logic; I cannot name them as reset enables.

---
# Addendum (2026-12-12): vendor slot-17 patch, state-4 path, where 0x0A comes from
[CODE] unless marked [INFER]. The dumped ROM already contains the vendor patches, so the ORIGINAL bytes under a patched dword are not visible.

## A. Vendor slot 17 (ROM 0xB4B0 -> 0xD02C4 -> 0xD0C44) vs ROM wake helper 0xB4AE
What the stub does: ROM 0xB4AE still executes its `push {r4,r5,r6,lr}`; the patched dword at 0xB4B0 (replacing a 16-bit instruction plus the first half of a BL; the original is not recoverable from the patched dump) is `b.w 0xD02C4`, which does `pop.w {r4,r5,r6,lr}; b.w 0xD0C44`. So 0xD0C44 is a full replacement for the whole body of 0xB4AE.

Original body (from the surviving ROM bytes 0xB4B6..0xB51E):
1. `bl 0x85F58` (= `mrs r0,ipsr; bx lr`): if in interrupt context, return. 
2. `[0x2026AB]==0` -> return (sleep feature off).
3. irq off (0x45EE); **`0x173F4(0x204274, mask1, opt1, timeout 0)`** = poll/clear the wake event-flag group 0x204274 (via 0x1A540).
4. `0xAE9C([0x2022B9])`.  ret 0 -> `0xB310` (HW-woke bookkeeping: baseband clock resync via 0x9CA6/0x9C42, ...); ret 2 -> just restore irq; ret 1 -> restore irq; if `0x45E8()` (in critical/irq-disabled) != 0 then `[0x2022C8]=1`, return; else **`0x173F4(0x204274,1,1,timeout -1)` = wait-forever for the wake flag**.

Vendor body (0xD0C44..0xD0CAE), differences:
- NEW at entry: `0x4674(0x204298)`: an RTOS semaphore/queue "give" on object 0x204298 (wakes a waiting task, else count++ at +8). It runs BEFORE the IPSR and enable checks, i.e. even from ISR context. [INFER: signals the sleep/wake task that a wake was requested.]
- The poll/clear `0x173F4(0x204274,1,1,0)` is MOVED from before the wake to only the ret==1 (we really woke) branch, after the wake. Original cleared the flag every call; vendor only after an actual wake. [INFER: fixes a lost/stale-wake-flag race: a stale flag made the later wait-forever return immediately or never.]
- IPSR check, 0x2026AB check, irq off/on, `0xAE9C([0x2022B9])` argument, 0xB310 on ret 0, the `[0x2022C8]=1` marker and the final `0x173F4(...,-1)` are unchanged.
Conclusion: the vendor patch fixes a flag/semaphore ordering race in the wake path. It does NOT add a timeout. **Gaps (all still unbounded): the 0xAEDC spin on 0x320050 bit0 (unchanged; 0xAE9C is not patched), and the wait-forever `173F4(...,-1)` on flag group 0x204274 in the ret==1 non-critical branch.** A timeout/force-exit patch at 0xAEE0 (section 3 above) does not conflict with the vendor patch, because 0xAE9C is reached unchanged from 0xD0C44 (call at 0xD0C66). Do not patch 0xB4B0 or 0xD0C44.
Note the NMI handler 0x5EEA has its own copy of the 0xAE9C logic (spin at 0x5F1C), unaffected.

## B. State-4 path (eSCO), entry to ~7 ms
Entry: SM state 6 / ev 0xD -> 0x3C800 -> (eSCO) `0x3C854: bl 0x3C61A; return 4`.
0x3C61A builds LMP_eSCO_link_req (flag 0x4000 set; PDU type byte 0xFE, ext opcode 0x0C, fields from conn+0xB8..0xC3, +0xD6 handle, +0x101) in a buffer from 0x26C72, then tail-calls **0x369FE/0x36A06 = LMP send**: optional hook `[0x202DB4+0x10]` (zero idle), ACL lookup 0xFD6A, opcode table 0x26DCC (arms the response timer via 0x26DF6, per findings/003 section 6), irq off/on (0x45EE/0x45F6), 0x7BA3E / 0x28F8E checks, enqueue 0x7B9FE.
Call-graph walk of this whole path (27 functions, direct + table edges): **no peripheral register access, no 0xB4AE/0xAE9C wake, no 0x2F46E/0xA1EC baseband-clock read, no polling loop.** Only the allocator-failure reset 0x5ED6 (via 0x1797A) shows up. So the trip is NOT synchronous inside state-4 entry. [HIGH for direct graph]

What runs in the remaining ~7 ms is asynchronous, i.e. interrupt context:
- All external IRQs go through trampolines at 0x312/0x324/0x336/0x348/0x3B2 -> **0x16CCE**, the baseband/timer ISR. It reads interrupt controller **0x314004 (status) / 0x31400C**, keeps a shadow at 0x202748, and **loops (`b 0x16CF6`) until the status is clear**: livelock candidate if a bit is never cleared by its handler. Handlers: bit1 -> 0x1B860, bit0 (+0xC bits) -> 0x1B918 (and 0x1B784), bit0x2 -> 0x1B9DA, bit2 -> 0x1BA84, bit0x20 -> 0x1BBCE, bit0x10 -> 0x1BD8C, bit0x8 -> 0x1BEAC (timers; 0x1BD8C/0x1BEAC also appear in the 0xB310 wake bookkeeping).
- 0x1B918 -> 0xC6F4 -> 0xD100 -> 0x1C3B6 -> **0xB4AE**: the wake helper IS re-entered from ISR context, but both ROM and vendor versions bail on IPSR != 0 (vendor still posts semaphore 0x204298 first). So an ISR re-entry of the wake does not spin. 0x1BEAC -> 0xC410 -> 0xA1EC is a baseband-clock READ in ISR context (no spin).
- Tx of the LMP PDU itself is scheduler/baseband driven (0x64A2A/0x64B9A, not decoded for HW waits).
I could not find a specific clock/PLL/wake operation that state 4 adds. The most concrete remaining candidates are therefore (1) the 0x16CCE interrupt-status livelock, (2) the unbounded wake spin 0xAEDC reached via an ISR-less path (state-0 wake completing was observed, so now only if a second non-ISR wake occurs, e.g. LMP-timer or SM callbacks: callers of 0xB4AE that are not ISR-gated are the ~100 listed in cl.py), (3) the wait-forever 0x173F4(...,-1) which blocks the task, not the CPU.
Cheap discriminators: BTRD 0x314004 and 0x31400C repeatedly right after state 4 (a bit stuck high = ISR livelock, handler is the one for that bit); BTRD 0x320050/0x320028 repeatedly across the 7 ms (bit0 stuck high = wake spin); BTRD 0x202748 (shadow status) as a cross-check.

## C. Where HCI 0x0A comes from and why it is "safe"
- **0x395DA (slot fill) calls 0x394AE (slot search); `cmp r0,#0xff; moveq r0,#0xa; pop` at 0x395F4..0x395FA** returns 0x0A when no SCO conn struct is free. 0x394AE returns 0xFF at 0x3956C / 0x39560 when conn structs at 0x2066CC (+0xD0 bit 0x1000 = in use) are all taken (slot 0 is special: reserved for the handle in [0x203500] when nonzero; first free of slots 1..2 otherwise).
- Status travels back through 0x396B4 -> worker 0x14342 (`bl 0x396b4` at 0x143BE, `cbz r0` at 0x143C2: nonzero -> `0x41BBE(acl, conn, status, r7)` at 0x143CC = Synchronous_Connection_Complete event with that status, then `0x2950E`). No SM state is entered, no LMP sent, nothing deferred.
- Therefore the 0x0A route skips everything after allocation: the eSCO LMP request (0x3C61A/0x369FE), the response timer and the SM state-4 wait. It is graceful simply because the failure is detected synchronously at allocation, before any LMP/timer/IRQ-driven work exists.
- Side note: 0x3959A (`movs r0,#0xA` at 0x395A0) is NOT an error; it picks a unique SCO link handle starting at 10 and incrementing.
- 0x3D694 (SM state 4, ev 0xB = peer reject/timeout) re-posts an internal Setup_Sync (opcode 0x428, legacy params, bit 0x4000 cleared) via 0x293FE to the same worker 0x14343: so a state-4 failure re-enters the worker and tries legacy SCO. A forced failure at state 4 therefore does not give 0x0A; it loops into a second allocation.
- Forcing the graceful route as a diagnostic: patch 0x395F4's dword to always take the error branch, or simpler, hook 0x395DA entry to return 0x0A. This proves the host/stack side survives, but it denies SCO; it does not fix state 4.

---
# Addendum 2 (2026-12-12): SCO activation path, routing gate, PCM-domain first access
## 0. TOOL BUG FOUND AND FIXED - earlier "not reachable" claims are partly void
My call-graph scanner ignored predicated calls (`blne`, `bleq`, `blhs`, ...), which Thumb-2 emits inside IT blocks. After fixing it, several earlier negative results change:
- findings/007 section B ("state-4 entry reaches no peripheral and no wake") is WRONG. The LMP send 0x36A06 reaches **0xB4AE -> 0xAE9C via 0x2A334** (0x2A334 = "ACL wake/schedule": `bl 0x2A17C` (ACL lookup), `bl 0xB4AE`, then scheduler checks 0x1CF14/0x1CF4E/0x1CAF6/0x1BFDC/0x2E2E6) and many baseband (0x318xxx) and 0x314000 accessors. So the wake spin 0xAEDC is reachable again in state 4, in non-ISR context.
- The earlier 003 claim that PCM is only touched "once data flows" is refined below: PCM-domain access is at link-up, not at data flow.
Re-run result for worker/setup roots (0x14342, 0x6E024, 0x396B4): still only the debug trace FIFO (0xA956); no change there.

## 1. Activation path (after the peer accepts) to the first PCM-domain access [CODE]
LMP_accepted (0x3DF50) posts SM event 0xA -> state 4 row -> **0x3C56C** (success). In 0x3C56C, eSCO (conn+0xD0 bit 0x4000) does `bl 0x39D9E` (0x3C5CE); SCO takes the other branch. 0x39D9E -> 0x3B776 / 0x39D00 -> **0x65AF2 = SCO link start** (baseband setup).
Order inside 0x65AF2 before any PCM access:
1. 0x146BC, hook `[0x208D9C+0x138]` (if nonzero it is called and a nonzero result aborts everything), 0x398F8, 0x5AB94 (HCI-active flag).
2. conn+0xE4 routing field: `0x65BB2..0x65BBC` copies **[0x20266E] bits[5:3]** (read as `[0x20266C+2]>>3`) into conn+0xE4 bits[26:24].
3. 0x619BE, **0x67184** (0x318D10/D58/D1C/D98 writes) and **0x389B0** (0x318D00/D04 channel config). Neither polls.
4. `0x65BFA: tst e4,#0x7000000; beq 0x65C10`.
5. **PCM start**: `0x65C10: if [0x204460+0x38] != 0x0A: bl 0x5E9C6(slot)`; then `e4 |= 0x200000`.
Only after that: 0x38B1C / 0x38DA6 / 0x385C0 (0x318xxx channel tables), 0x5A1CC, and the data-service setup (0x65D40..).
PCM start function **0x5E9C6(ch)** (ch<=3), exact register order:
1. `0x5E9D2..0x5E9DC`: **`ldr r1,[0x350000+0x34]; r1|=2; str`** - the FIRST PCM-domain access (0x350000 = peripheral clock/reset controller; bit1 of +0x34 is touched ONLY by 0x5E9C6 (set) and 0x5EA24 (clear)).
2. mode byte `[0x203895]`: 0 -> `0x7B8AC(0,ch)` then **0x5E26A** (PCM program); 1 -> `0x7B8AC(1,ch)` then **0x5E584** (I2S); 2 -> `0x7B8AC(2,ch)` only.
   - 0x7B8AC: irq off, **`ldr [0x351000+0x94]`** (0x7B8B8) read-modify-write, `str` (0x7B8E8).
   - 0x5E26A (PCM): `ldr [0x351000]` (0x5E282, only if [0x203898]!=0), writes `0x351000`, `+0x20`, `+0x2C`, `+8+8*ch`; `0x7758(0xC0)` writes **0x3200B8 = 0xC0** (clock select, 0x5E33E); `[0x320000+0x78]=0x0D0D0D0D` (0x5E3A2, unless [0x203880] bit0). Config bits come from [0x20266C]/[0x20266D..].
   - 0x5E584 (I2S): 0x5E542 then **`ldr/str [0x352000+0x108]`** (0x5E594/0x5E5DC), writes 0x352000+0x100/+0x104/+0x10C.
   [0x203895] is set by the Voice_Setting / air-coding parse in the Setup_Sync accept/handler code (0x6E4D0, 0x6EA9E, `strb r3,[r2]` at 0x6EB7C etc.), not by 0xFC6D. **Idle RAM dump has [0x203895]=0x01 (I2S mode)**, so the default activation uses 0x350000+0x34, 0x351000+0x94, then 0x352000+0x108.
The data pump 0x65602 (later, reads 0x351000+0x1C/+0x30 and has an unbounded wait `0x656E8: ldr [0x351000+0x1C]; cmp; beq`) only runs through thunk 0x65786 when `[0x204460+0x38]==1`; default is 0, so it is not reached by default and cannot be the 7 ms event.
Timing fit [INFER]: ~7 ms is a plausible LMP round trip for the headset accepting; a state variable sampled just before the accept would still read "4". So "reset after state 4" = "reset when the accept is processed and 0x65AF2 starts the link".

## 2. Does routing gate the PCM accesses? YES for the activation path [CODE]
- `0x65BFA: tst conn+0xE4,#0x7000000; beq 0x65C10`. With routing 0 (PCM) it falls to 0x65C10 and calls 0x5E9C6. With routing != 0 (HCI = 1) it SKIPS 0x65C10 entirely: no `bl 0x5E9C6`, so none of 0x350000+0x34, 0x351000, 0x352000, 0x3200B8, 0x320078 accesses of 0x5E9C6/0x5E26A/0x5E584 happen. The routing value is latched into the conn at 0x65BB2 from [0x20266E] bits[5:3], so 0xFC1C {01 02 00 00 00} BEFORE Setup_Sync gives routing 1. Idle [0x20266C..F] = d2 00 04 00, i.e. byte2 bits[5:3] = 0 = PCM.
- `0xFC6D` (0x12688) writes [0x20266C+3], bit1 of [0x20266C], bits[7:6] of [0x20266E] and bits[5:3] of [0x20266C] (the I2S/PCM interface rates). It does NOT write the mode byte [0x203895] and is not consulted by 0x65AF2's PCM test. So {00 00 00 00} does not by itself avoid 0x5E9C6; routing != 0 does.
- Under routing 1 the rest of 0x65AF2 (0x318Dxx channel config, 0x38B1C/0x38DA6/0x385C0 baseband tables, 0x65D4C `[0x20266C+2]>>6==1 -> 0x5B318`) is unconditional and still runs. Teardown 0x66104 also branches on conn routing (`ubfx e4,#0x18,#3; cmp #1` at 0x66142).
- Accesses that happen REGARDLESS of routing (flag): the 0x318xxx/0x314000 baseband accessors above, the wake handshake (0xB4AE/0xAE9C via 0x2A334 in state 4, 0x1C700 in the link-up path 0x3B776: **a second wake right at link start**), and the first-reset-side 0x32A000 timer. If the hang is one of these, the routing fix will not help. Dynamic check: [0x20266E] and conn+0xE4 bits[26:24] are readable after Setup_Sync; if the board sees routing==1 in the conn and the reset persists, the stall is NOT 0x5E9C6.
- Caveats: indirect calls are not covered (RAM hook table 0x208D9C: +0x138 is called at 0x65B3C; zero at idle). Hook installs by the vendor blob would run before the routing test.

## 3. Most likely bus-hang access
If the cause is an unclocked PCM-domain peripheral, the first and therefore tripping access is **0x5E9D6 `ldr r1,[0x350000+0x34]` (RMW 0x5E9D6..0x5E9DC)** at the start of 0x5E9C6; the next ones are 0x7B8B8 `[0x351000+0x94]` and (I2S default mode) 0x5E594 `[0x352000+0x108]`. A read from an unpowered domain stalls the AHB master instead of faulting, matching "no ARM fault".
Missing enable [INFER]: 0x350000 is the clock/reset controller (+0x2C = reset pulse, +0x30 = enable mask, +0x34 = PCM enable bit1, +0x38/+0x3C = set/clear). For the 0x352400 serial block the ROM does the full sequence (0x18504: `+0x30 &= ~0x18; +0x2C=8; +0x3C=0x18; +0x38=0x18`) and enables its domain through **0x776C(domain)** (sets 0x320000+0x94 |= 3 for every domain, then per-domain bits in 0x350000: domain0 +0x94|=0x20, domain1 +0x94|=0x100, domain4 +0x38=0x18, domain6 +0x38=2). The only callers of 0x776C are 0x18540/0x1884E with domains 3 and 4 (serial/trace). **Nothing in ROM calls 0x776C for the PCM/I2S domain (or 0x350000+0x38 for any PCM bit), and 0x5E9C6 only sets +0x34 bit1.** So the PCM domain must be powered/clocked by hardware default or by the host/vendor patch; on a part where it is not, 0x5E9D6 is the first thing to hang. The 0x320000+0x94 |= 3 clock request is also only done via 0x776C. Cheapest probe: BTRD 0x350000+0x34 from the host while idle (if THAT read stalls or the chip resets, the domain is dead); BTRD 0x320094 and 0x350094 for the state of the request bits. Candidate fix without changing routing: patch 0x65C16-0x65C1C so `bl 0x5E9C6` is skipped (target dword at 0x65C18: `itt ne` + `movne r0,r6`; make the `movne`/`blne` pair NOPs) - equivalent to routing=HCI for the PCM start only.
Simpler host-side variant: the test at 0x65C12..0x65C16 is `[0x204460+0x38] != 0x0A`. A BTWR of byte **0x204498 <- 0x0A** (RAM, no patchram) makes 0x65AF2 skip `bl 0x5E9C6` for every routing. Caveat: the same byte is also compared with 1 (0x6578A gate for the data pump) and 2 (0x65D7C); 0x0A is an existing value with unknown owner (writers at 0x7D4FA/0x7D65A not decoded), so treat it as an experiment. Instead of the 0x65C18 NOP idea above, prefer this write.

---
# Addendum 3 (2026-12-12): PEER-FREE REPRO via HCI Write_Loopback_Mode, and fix ranking
## 1. PEER-FREE REPRO - the ROM already has it (HIGH, code-read)
**HCI Write_Loopback_Mode, opcode 0x1802 (OGF 6 / OCF 2), 1 parameter byte, value 1.** Table 0x89868 (OGF6): OCF1 0x7D4F1, OCF2 0x7D65B, OCF3 0x7D6FD, OCF4 0x7D709. Handler 0x7D65A:
- param > 3 -> status 0x12. If `[0x204460+0x38]` already equals the param it returns at once (so send 0 first to re-arm).
- modes 2/3 first call 0x2C644 (non-zero -> status 0x0C). Mode 1 and 3 do `bl 0x7D4FA(mode, nconn)`; nconn is 1 or 3 derived from 0x4ACC `[0xB0]` and limits at [0x2025A6+8/9]; mode 0 and 2 go to teardown 0x7D602.
**0x7D4FA builds a fake local ACL plus SCO connections and runs the real SCO link start:**
1. `[0x204460+0x38] = 0x0A` (0x7D506; 0x0A = "local loopback active", this is the byte the 0x65C16 compare tests).
2. disallowed (status 0x0C) if `[0x204460+0x3B]&3` or `0xFB9C()` != 0 (some connection already exists).
3. `0xF7DE(0)` allocates an ACL slot, `0xEE4A` gets its pointer; ACL gets handle 6 (`[acl+0x64]=6`), BD_ADDR from [0x202350].
4. for each of nconn: `0x396B4(acl, params, &conn)` (the SAME negotiate/slot-alloc as the real Setup_Sync), then conn+0xBE=6, +0xBC/+0xBD=0, +0xBA/+0xB8=0x1E, +0xD0 &= ~0x4000 (legacy SCO, not eSCO), +0xD7 = ACL index, +0xE4 |= 0x800000; `0x30314()==1` -> `0x41BBE` emits Synchronous_Connection_Complete.
5. **For the first conn (r4==0) `0x7D5F6: bl 0x65AF2(conn)` - the SCO link start, no peer, no LMP.** (Later conns call 0x392AA instead.)
So the whole "peer accepts" chain is bypassed and 0x65AF2 runs with a valid conn, valid ACL, correct routing latch and everything else it needs. Default (idle) [0x20266C] gives routing 0, so by default it also reaches the PCM start unless the loopback marker suppresses it - see below.
Teardown/re-arm: HCI 0x1802 with param 0 -> 0x7D602: for each conn with +0xD0 bit 0x1000: 0x66104 (this calls the PCM STOP 0x5EA24 for routing 0), 0x3933E, event 0x41622; then 0xFCEE for the ACL. A power cycle also resets everything.

### What it exercises (and the one catch)
Loopback sets `[0x204498]=0x0A` BEFORE 0x65AF2, and 0x65C12..0x65C1C is `if ([0x204498] != 0x0A) bl 0x5E9C6`. So plain `0x1802 {01}` runs EVERYTHING in 0x65AF2 EXCEPT the PCM start (0x5E9C6). That is exactly the discriminator we need:
- **Repro A (no patch):** HCI `01 02 18 01 01` (raw command 0x1802 len 1 value 01) with routing 0 or 1. If the chip resets -> the culprit is routing-independent (0x318Dxx config, wake 0xB4AE/0xAE9C via 0x66062/0x6593A/0xA644 or 0x1C700 path, baseband tables, 0x66062 data setup, ...). If it survives, the culprit is the PCM start 0x5E9C6.
- **Repro B (PCM start included):** one patchram slot: dword at **0x65C14** `38 00 0a 28` -> `38 00 ff 28` (cmp r0,#0xff instead of #0xa; as LE dword 0x28FF0038, target word **0x19705**). Then `0x1802 {01}` also executes `bl 0x5E9C6` (first access `[0x350000+0x34]`). Use with routing 0 (default) to test the PCM clock-domain access with no peer.
- **Repro C (stub, no conn at all):** reuse the Read_RSSI hook stub from 004 section 7 with body `movs r0,#0; ldr r1,=0x5E9C7; blx r1` (calls 0x5E9C6(0); default mode byte [0x203895]=1 -> I2S path, [0x350000+0x34], [0x351000+0x94], [0x352000+0x108]) to isolate the PCM accesses; and `ldr r1,=0xB4AF; blx r1` to run the wake helper alone.
Expected HCI responses: Command_Complete for 0x1802 (status byte at [r6+5], 0 = ok, 0x0C = disallowed, 7 = no free slot), then one Synchronous_Connection_Complete event per conn from 0x41BBE. If the chip resets before those, that is the repro. Do routing variants by sending 0xFC1C first (routing is latched at 0x65BB2 from [0x20266E] bits[5:3] at link start).
Cautions: modes 2/3 need 0x2C644==0 (a local-loopback-with-ACL variant); mode 1 is the simplest. While `[0x204498]` is nonzero the Setup_Sync handlers 0x6E3E4/0x6E8C2 reject codec-0xFF requests with 0x12 (0x6E47E, 0x6E9D6), so send 0x1802 {00} (or reset) before real Setup_Sync tests.
Direct-call alternative (b): 0x65AF2(r0=conn) needs conn+0xD0/+0xD7/+0xE4/+0xB8..+0xC3, a valid ACL via 0xEE4A, buffers via 0x398F8, pools for 0x663EE/0x664C2; building that by BTWR is what 0x7D4FA already does safely, so use loopback instead. (a) posting event 0xA: it is just `0x3DB1E(conn, 0xA)` (0x3DF50 = `ldr r0,[acl+0x20]; movs r1,#0xA; b 0x3DB1E`); it also needs conn state bits[12:8]==4 (e4) and a valid ACL, so loopback is simpler and exercises 0x65AF2 more directly.

## 2. Fix ranking and the true culprit
Access probabilities (my judgement, static only; the loopback repro will settle it):
1. **0x5E9D6 `ldr/str [0x350000+0x34]` (routing-gated, in 0x5E9C6) - most likely (~50%).** Reasons: it is the only place the ROM touches a clock/reset domain that no ROM code ever initialises (nothing calls 0x776C/0x350000+0x38 for PCM), it sits on the success path exactly where the peer-dependent timing comes from, and the community symptom (#1461) is "crash only on SCO activation". Default routing is 0 (PCM), so a test without a successful 0xFC1C would hit it. If routing=HCI really was latched and it still resets, this drops sharply.
2. **Routing-independent accesses in the link start (~35% combined):** the baseband tables (0x38B1C/0x38DA6/0x385C0, 0x318D10..D98, 0x318D00/04 via 0x67184/0x389B0), the second wake (0x66062 -> 0x6593A -> 0xA644 -> 0xB4AE; 0x1C700 in 0x3B776) and the data-path setup. These are plain 0x318xxx register stores, no waits; they are also what every working BTstack/BlueZ SCO-over-HCI setup executes on other chips, so by themselves they are an unlikely hang.
3. **Wake spin 0xAEDC (~10%).** Weak because 0xAE9C returns 2 immediately when 0x320050 bit0 is already 0, which is expected right after the LMP exchange (core is awake); it only spins if the core is really in low power. It also does not look like a bus hang (it is a CPU loop), though interrupts are masked around it (0xB4AE disables irq at 0x45EE), which would starve an ISR-kicked hardware watchdog just like a bus hang would.
4. data pump 0x65602 / `[0x351000+0x1C]` wait (~5%): not reached by default ([0x204498]!=1).

Fix ranking by (likelihood of working x safety):
| # | Fix | Slot patch / write | Notes |
|---|---|---|---|
| 1 | Skip PCM start in the link-start (covers culprit 1 for ANY routing) | patchram dword **0x65C14**: `38 00 0a 28` -> `38 00 80 42` (cmp r0,#0xa -> cmp r0,r0; value 0x42800038, target word **0x19705**, next free slot, e.g. 27+ if 20-26 are the capture stubs) | `itt ne` then never executes `bl 0x5E9C6`. Only changes this call site. Also leaves 0x5EA24 (stop) unpaired, harmless (clears a bit that was not set; but see note). Best single fix if culprit is PCM |
| 2 | VSC routing=HCI (0xFC1C {01 02 00 00 00}) before Setup_Sync | none | zero-risk, but only helps if the culprit is the routing-gated PCM start; coordinator's hint that it did not help argues against 1 being the only cause |
| 3 | wake spin force-exit | dword **0xAEE0**: `01 0f fb d1` -> `01 0f 00 bf` (value 0xBF000F01, target word **0x2BB8**) | low risk, only matters if culprit 3 |
| 4 | BTWR 0x204498 <- 0x0A | none | emulates loopback marker: skips 0x5E9C6 but ALSO makes Setup_Sync handlers 0x6E3E4/0x6E8C2 return 0x12 for coding 0xFF requests (0x6E47E/0x6E9D6) and changes the 0x65D7C/0x6578A gates. Experiment only |
| 5 | skip a routing-independent access | would need the loopback result to name it | not recommended blind |
Note on fix 1 safety: 0x5EA24 (PCM stop, called from 0x66104 on teardown for routing 0 conns) does `[0x350000+0x34] &= ~2` plus 0x7B888 `[0x351000+0x94]` RMW; if the PCM domain is dead those will hang on teardown instead, so also make routing 1 (fix 2) so teardown takes the HCI branch, i.e. use fixes 1 and 2 together.
If Repro A resets: the culprit is routing-independent; next bisect by calling suspects directly from the Repro C stub: 0x67184(0), 0x389B0, 0xB4AE, 0x66062(conn) in turn.

---
# Addendum 4 (2026-12-12): why loopback returns 0x0C, timing reconcile, re-rank
## 1. Loopback 0x0C precondition [CODE]
Status 0x0C in the `0x1802 {01}` path comes ONLY from 0x7D4FA (modes 2/3 also from 0x2C644, not used for mode 1). Its two tests (0x7D50A..0x7D518):
1. **`[0x204460+0x3B] & 3 != 0`** -> 0x0C. That byte is the **scan-enable shadow**: Write_Scan_Enable (OGF3 OCF 0x1A, handler **0x7C4B3**, table 0x893F8) does `bfi [0x204460+0x3B] bits[1:0] = param` (0x7C4CE..0x7C4D2) and copies it to [0x202A99]; 0x2680C does the same from [0x202A98+1] at reset. Idle dump: **[0x20449B] = 0x06 -> bits[1:0] = 2 = page scan ENABLED (default)**. This is the gate that fires at idle.
2. `0xFB9C()` != 0 -> 0x0C. 0xFB9C loops i=1..[0x202330] (=0x0B ACL slots at idle), `acl=0xEE4A(i)`, counts ACLs with `[acl+0x1C]&0x100000` and state `[acl+0x1C] bits[7:3] >= 2` (connected). At idle with no connection it returns 0, so this one is NOT the blocker.
**Peer-free fix: send Write_Scan_Enable `0x0C1A {00}` (scan disabled) first, then `0x1802 {01}`.** HCI Reset does not help (0x2680C re-applies the default [0x202A98+1]=2). Re-enable scan afterwards with `0x0C1A {02}` if needed; re-arm loopback with `0x1802 {00}` (0x7D602 teardown) before another run. Mode 1 after success also does `strb r5,[0x204498]` (0x7D6EC), so [0x204498] ends = 1 in loopback.
(The fabricate-conn routes are therefore only a fallback; if scan-disable does not unblock, the minimum for a direct `0x65AF2(conn)` is a valid ACL via 0xEE4A with the conn at 0x2066CC+k*0x150, +0xD0 bit 0x1000, +0xD7 ACL index, +0xE4 routing/slot bits, +0xB8..+0xC3 params, which is what 0x7D4FA builds; not recommended.)

## 2. Timing reconcile
(i) **When does link start run?** Not scheduled. Setup_Sync -> worker -> state 0 -> `0x64D64(acl,2,cb 0x3C8AD)` which only POSTS a message to queue 0x209240 and signals task flag 0x80 (0x1741E/0x407A2): a task-level callback, no delay; callback = `0x3DB1E(conn,0xD)` (0x3C8AC) -> state 6 -> 0x3C800 -> LMP req -> state 4. All of that is a few hundred instructions (<1 ms CPU) except the wake in 0x2F46E (state 0, 0x3CA84), which can take the sleep-exit time. State 4 then WAITS for the peer. **0x65AF2 runs only when LMP_accepted arrives (0x3DF50 -> event 0xA -> 0x3C56C): there is no eSCO-instant delay between accept and link start.** So link start = state4_entry + peer RTT. With your numbers (reset at state4+~7 ms), link start happens at ~6.3 ms after state 4 and the reset 0.7 ms later: **fully consistent with "CPU active until ~0.7 ms before the reset"** - the freeze begins at the lethal one-shot access, the reset follows ~0.7 ms later (a short hardware stall timeout, e.g. ~2^15 cycles at 40 MHz = 0.8 ms; this is a bus/CPU-stall detector, not the slow 26 ms figure). The 26-28 ms is just Setup_Sync -> reset = wake/admission time (state 0, ~19-20 ms) + LMP RTT (~6 ms) + 0.7 ms.
Decisive observation for "state 4": **`0x3DB1E` writes the new state (bfi e4 bits[12:8]) only AFTER the handler returns (0x3DCF0), and 0x3C56C emits Synchronous_Connection_Complete (0x41BBE at 0x3C612) after link start (0x3B776 at 0x3C5F8 / 0x39D9E at 0x3C5CE).** A stall inside link start therefore leaves the conn state at 4 and no completion event, exactly as observed. If the link had come up and run 20 ms of frames, the state would be 7 and the completion event would already have been sent. So the "link runs, then dies on data frames" hypothesis is refuted; the access is inside the 0x3C56C handler.
(ii) **Data path:** `[0x204498]` (= [0x204460+0x38]) = 1 is written only by Write_Loopback_Mode mode 1 (0x7D6EC `strbeq r5,[r7,#0x38]` after 0x7D4FA succeeds; mode 3 stores 3; modes 0/2 store 0/2; init 0xEEF2 stores 0; 0x7D4FA stores 0x0A only during its own link start). In a real Setup_Sync it stays 0, so the data pump 0x65602 (and its unbounded wait 0x656E8 on [0x351000+0x1C]) is never reached; it is a loopback-only path. For routing 0 the PCM-to-baseband frame flow is hardware; for routing 1 the ISR/scheduler services bounded buffers (0x66D56 etc., no waits found).
(iii) **26 ms resource-grant timeout:** none found reachable from activation. The only clock-grant handshake in the ROM is the sleep/wake pair (0x320028 request 0x205, 0x320050 bit0 ack), reached at 0x39D20 -> 0x1C700 -> 0xB4AE (before the PCM stop) and again via 0x66062 -> 0x6593A -> 0xA644 -> 0xB4AE inside 0x65AF2; no PMU/PLL-lock polling with a ROM-visible timeout exists.

## 3. New finding: a PCM-domain access happens BEFORE 0x65AF2 (stop, then start) and re-rank
Link-up for eSCO is `0x3C56C -> 0x39D9E -> 0x39D00`: `0x1C358` check, `0x1C700` (wake, see above), **`0x66104(conn)` at 0x39D42**, then `0x65AF2` at 0x39D48. 0x66104 ends with `0x661BE: tst e4,#0x7000000; itt eq; moveq r0,r5; bleq 0x5EA24` = **PCM STOP for routing 0 (0x661C6)**: `ldr/bic/str [0x350000+0x34]` at 0x5EA2C..0x5EA36, then (mode byte [0x203895]=1) 0x7B888 (`[0x351000+0x94]` RMW) and 0x5E5FC (0x352000). So for routing 0 the FIRST PCM-domain access is **0x5EA30 `ldr [0x350000+0x34]`** in the stop, a few hundred instructions before the start's 0x5E9D6. Both are skipped when routing != 0.
Correction to the previous fix table: patching only the START (0x65C16) is NOT enough; the stop (0x661C6) would hang first. Use one of:
- routing=HCI (0xFC1C {01 02 00 00 00}) before Setup_Sync (skips both), or
- make both functions no-ops (routing independent): patchram **0x5E9C6**: `10 b5 04 46` -> `01 20 70 47` (movs r0,#1; bx lr; dword 0x47702001, target word **0x17A71**); patchram **0x5EA24**: `10 b5 04 46` -> `00 20 70 47` (movs r0,#0; bx lr; dword 0x47702000, target word **0x17A89**). Two free slots (21+ if 20-26 hold capture stubs; any >=27). This also covers the teardown/stop at 0x66104 and the PCM-stop in the loopback `0x1802 {00}` teardown.
Re-rank (consistent with "CPU active until ~0.7 ms before reset" AND "state stays 4"):
1. **PCM STOP+START in the link-up handler (routing 0): ~55%.** One-shot access inside 0x3C56C, then ~0.7 ms hardware stall timeout. Routing=HCI should avoid it; if routing=HCI was truly latched (check conn+0xE4 bits[26:24]==1) and it still resets, drop to ~10%.
2. **Wake handshake inside link-up (0x39D20 -> 0x1C700 -> 0xB4AE -> 0xAE9C, and again via 0x66062 chain): ~20%.** Same timing signature (irq masked in 0xB4AE, CPU spinning), routing independent, only if 0x320050 bit0 is 1 at that moment.
3. Other routing-independent link-start register writes (0x67184, 0x389B0, 0x38B1C/0x38DA6/0x385C0, 0x318Dxx): ~20%, plain stores, but they are the only suspects that survive routing=HCI.
4. Data-frame servicing: <5%. Refuted by the state-4/no-event observation and by the pump being loopback-only.
Discriminating reads while the CPU is frozen (backplane reads do not need the CPU): BTRD 0x320050 and 0x320028 (spin candidate), 0x350034/0x351094 (PCM domain readable?), 0x202748 and conn+0xE4 (stuck at state 4). Repro plan: `0x0C1A{00}` then `0x1802{01}` (PCM start skipped, tests everything else incl. the 0x65AF2 wake chain); then patch 0x19705 (`38 00 ff 28`) to include the start; then `0x1802{00}` exercises the PCM stop through 0x66104.


## Addendum 5 - loopback reconcile + stub bisect spec (sonnet-5-5, static)

### 5.1 Why loopback built only the ACL (CORRECTS Addendum 3)
Addendum 3 claimed 0x7D4FA unconditionally runs the SCO link-up. WRONG. Findings:
- `0x7D65B` (Write_Loopback_Mode) dispatches mode 1 and 3 to `0x7D4FA(mode, nconn=r4)`; mode 2 goes to `0x7D602` (no ACL/SCO build); mode>3 -> 0x12.
- `r4` (= nconn, the number of SCO conns to build; 0x7D4FA loops `cmp r5,#0; bls end`) is derived from the byte `[*0x201F1C + 0xB0]` via a tbb table (0x7D6A4): 0,3 -> 0; 1,2 -> 3 if `[0x20264C]&2` else 1; 4,5,6 -> 1; >=7 -> 0 (r4 stays 0).
- That byte is NOT a connection state. It is the controller power/bring-up state written by 0x14736 (sequence 0x941 -> nibbles 1,4,9), and it is **9 at idle (RAM dump confirms 0x09) and stays 9**. So nconn = 0: the SCO loop body (0x396B4 / 0x41BBE / 0x65AF2) executes zero iterations. Matches the board result (ACL complete only).
- Side effects: 0x7D4FA stores 0x0A to `[0x204460+0x38]` on entry; after it returns 0 the caller overwrites it with the mode (1 or 3).
- No Write_Loopback_Mode value can create the SCO conn at idle (needs state byte in 1..6, i.e. a mid-bring-up state). Loopback-alone cannot reach 0x65AF2. Dead end.

### 5.2 Follow-up Setup_Sync under loopback: no clean peer-free path
- Mode 1 ([0x38]==1): the dispatch gate 0x6CF0A blocks every opcode except Reset 0x0C03, 0x0C31, 0x0C33, 0x0C35, 0x1005, 0x1801, 0x1802 and all OGF 0x3F. Setup_Sync (0x0428 / 0x043D) is rejected there (this is also why anything issued after 0x1802{01} fails).
- Mode 3 ([0x38]==3): 0x6CF0A allows it. Enhanced (0x043D) with tx codec 0xFF is rejected 0x12 when [0x38]!=0 (0x6E47E in 0x6E3E4; 0x6E9D6 in 0x6E8C2); non-0xFF codec passes that gate. Legacy 0x0428 has no [0x38] gate at all.
- BUT even if it passes, Setup_Sync only posts an LMP_(e)SCO_link_req to the fake ACL 6 and enters state 4 waiting for ev 0xA (LMP_accepted). 0x3C56C -> 0x39D9E -> 0x65AF2 runs only on that event, which needs a peer (or a self-injected event; nothing in loopback loops LMP back). Also 0x396B4 may reject first (fake ACL has no remote features / SCO support). I found no HCI sequence that reaches 0x65AF2 without a peer. Speculative, untested probe if wanted: `0x1802{03}` then `0x0428` handle 6 voice_setting 0x0060 pkt 0x0020 (HV3): expected = Command Status then no completion; it WOULD exercise the 0x36A06 -> 0xB4AE wake path on send (a partial test of suspect d). Not recommended over the stub bisect.
=> Use the stub bisect below. It is the only peer-free discriminator.

### 5.3 Stub bisect spec
**One hook for all stubs.** Same hook as findings/004 s7 (Read_RSSI -> 0x7D218). Only the stub BODY at 0x212180 changes between tests; the slot, value and target never change.
- Slot **27**. Value dword at 0xD0000+4*27 = **0xD006C** = `0xBFB2F194` (b.w 0x212180, halfwords F194 BFB2).
- Target word at 0x310000+4*27 = **0x31006C** = `0x0001F486` (0x7D218>>2).
- Enable: OR bit 27 into the bitmap at 0x310204 (read-modify-write; vendor 1-19 + capture 20-26 already set, so expect 0x0FFFFFFE if those are all enabled; do NOT clobber).
- Procedure per test: (1) BTWR zero 0x212100..0x212118 (6 words); (2) write the stub bytes to 0x212180; (3) write value+target words, set bit 27; (4) send ONE Read_RSSI (0x1405); (5) read 0x212100.. and 0x310204 and check the chip still answers; (6) power-cycle between suspects that reset.
- Stub max 140 bytes (0x212180..0x21220C): no overlap with scratch 0x212100..0x212118 or the capture stub region 0x212400.
- Each stub: BEFORE sentinel `0xB1F000NN` -> [0x212100], `dsb`, then ONLY the access under test, then AFTER `0xA7F000NN` -> [0x212104] (where applicable), then re-implements the hooked first dword (`cmp r2,#0; bne; b.w 0x7D232; cmp r2,#0xC; b.w 0x7D21C`) so Read_RSSI completes. Clobbers only ip, r3 (and r0/r4/r5 saved where used).
- Extra diagnostics in [0x212108] (value read), [0x21210C] (MID sentinel `0xC0DE00NN` = the read half survived), [0x212110] (readback after write), [0x212114] (T6 only: 0x320050 after).
- Interpretation: BEFORE present + AFTER absent + chip reset/hung = that access is the lethal one. AFTER present = access harmless in isolation (idle context). MID present but AFTER absent = the WRITE half is lethal (read survived).
- No stub spins unbounded. Only T6/T10 loop and they cap at 1024 polls.

Assembler source (built with arm-none-eabi-gcc -c -x assembler-with-cpp -mcpu=cortex-m3 -mthumb -DT=<id> -DN=<id>; link with `-Ttext 0x212180`, `--defsym T7d232=0x7d233 --defsym T7d21c=0x7d21d`) is in the scratchpad (`bis/bis.S`, `bis/build.sh`); the bytes below are the authoritative artifact.

| id | suspect | NN | does exactly |
|---|---|---|---|
| T0 | control | 00 | sentinels only, no access (verifies the hook/install path first) |
| T1 | (a) | 01 | `ldr [0x350034]` -> [0x212108] |
| T2 | (b) start | 02 | read 0x350034 (MID), then `|= 2`, `dsb`, readback -> [0x212110] |
| T3 | (b) stop | 03 | read 0x350034 (MID), then `&= ~2` (what 0x5EA24 does first), readback |
| T4 | (c) PCM | 04 | read [0x351094] (MID), then identity write-back (RMW, same value) |
| T5 | (c) I2S | 05 | read [0x352108], then identity write-back |
| T6 | (d) wake forced | 06 | read 0x320028/0x2C/0x50 -> [..08],[..10],[..0C]; write 0x205 -> 0x320028; poll 0x320050 bit0 up to 1024; AFTER = `0xA7F00000 + iterations`, `0xA7F0FFFF` if never cleared; 0x320050 after -> [0x212114] |
| T10 | (d) wake faithful | 0A | same as T6 but gated exactly like ROM 0xAE9C: skip if [0x320028]&0x400 (sleep disabled) or [0x320050]&1==0 (awake). At idle the chip is awake so T10 does nothing and AFTER = 0xA7F00000; only informative if 0x320050 bit0 is set |
| T7 | (d) monitor | 07 | read-only: 0x320028 -> [..08], 0x320050 -> [..0C], 0x32002C -> [..10]; no write |
| T8 | (e1) | 08 | 0x67184's first store: `[0x318D10..0x318D18] = 0` (it zeroes 3 words at 0x318D10 + 24*idx via 0x8603C with r1=0; idx 0 here). Old value -> [..08] |
| T9 | (e2) | 09 | proxy for 0x389B0 (its 0x318D00/04 stores are data dependent, not extracted): read 0x318D00, identity write-back |

Stub bytes (hex, little-endian, as written to 0x212180):
- T0: `dff820c0084bccf80030bff34f8f074bccf80430002a01d16bf64bb80c2a6bf63db80000002121000000f0b10000f0a7` (48 bytes)
- T1: `dff828c00a4bccf80030bff34f8f09480068ccf80800084bccf80430002a01d16bf647b80c2a6bf639b80000002121000100f0b1340035000100f0a7` (60 bytes)
- T2: `dff840c0104bccf80030bff34f8f0f480368ccf808300e4bccf80c30036843f002030360bff34f8f0368ccf81030094bccf80430002a01d16bf63bb80c2a6bf62db80000002121000200f0b1340035000200dec00200f0a7` (88 bytes)
- T3: `dff840c0104bccf80030bff34f8f0f480368ccf808300e4bccf80c30036823f002030360bff34f8f0368ccf81030094bccf80430002a01d16bf63bb80c2a6bf62db80000002121000300f0b1340035000300dec00300f0a7` (88 bytes)
- T4: `dff834c00d4bccf80030bff34f8f0c480368ccf808300b4bccf80c3003680360bff34f8f084bccf80430002a01d16bf640b80c2a6bf632b8002121000400f0b1941035000400dec00400f0a7` (76 bytes)
- T5: `dff834c00d4bccf80030bff34f8f0c480368ccf808300b4bccf80c3003680360bff34f8f084bccf80430002a01d16bf640b80c2a6bf632b8002121000500f0b1082135000500dec00500f0a7` (76 bytes)
- T6: `dff868c01a4bccf80030bff34f8f30b44ff448150024ab6accf80830eb6accf810302b6dccf80c3040f20523ab622b6d13f0010f05d00134b4f5806ff7d34ff6ff742b6dccf814300a4b44ea0304ccf8044030bc02e0084bccf80430002a01d16bf627b80c2a6bf619b80000002121000600f0b10000f0a70600f0a7` (124 bytes)
- T10: `dff878c01e4bccf80030bff34f8f30b44ff448150024ab6accf80830eb6accf810302b6dccf80c30ab6a13f4806f10d12b6d13f0010f0cd040f20523ab622b6d13f0010f05d00134b4f5806ff7d34ff6ff742b6dccf814300a4b44ea0304ccf8044030bc02e0084bccf80430002a01d16bf61fb80c2a6bf611b80000002121000a00f0b10000f0a70a00f0a7` (140 bytes)
- T7: `dff834c00d4bccf80030bff34f8f4ff44810836accf80830036dccf80c30c36accf81030064bccf80430002a01d16bf640b80c2a6bf632b8002121000700f0b10700f0a7` (68 bytes)
- T8: `dff838c00e4bccf80030bff34f8f0d480368ccf808300c4bccf80c300023036043608360bff34f8f084bccf80430002a01d16bf63eb80c2a6bf630b8002121000800f0b1108d31000800dec00800f0a7` (80 bytes)
- T9: `dff834c00d4bccf80030bff34f8f0c480368ccf808300b4bccf80c3003680360bff34f8f084bccf80430002a01d16bf640b80c2a6bf632b8002121000900f0b1008d31000900dec00900f0a7` (76 bytes)

Notes and caveats:
- Idle context is the weakness: the lethal access might need the in-link context (clock domain enabled by the peer link, 0x320050 bit0 set during the wake, etc.). A clean pass in isolation does NOT clear a suspect; a hang/reset DOES convict it. T1/T2 are the most informative (a read of 0x350034 hanging from the CPU while the SDIO bridge read is clean would confirm the CPU-AHB vs bridge-path split).
- Hook caveat: the stub is the Read_RSSI hook, so run each test with no Read_RSSI traffic from the host stack, and fire exactly one.
- The earlier slot-17 vendor patch note and the T6 forced write when awake are untested behaviour; T6 forced write at 0x320028 while awake could itself have side effects (sleep request bits) - run last.
- Recommended order: T0, T7, T1, T4, T5, T8, T9, T2, T3, T6 (power cycle between any that wedge).


## Addendum 6 - in-sequence PCM enable stubs (T11-T15) (sonnet-5-5, static)

Context: Addendum 5 stubs T0-T10 all survived at idle ([0x350034] reads 0xFFFF with bit1 already set).

### 6.1 Calling convention / safety (answers Q1)
- `0x5E9C6`, `0x5E26A`, `0x5EA24` take a CHANNEL NUMBER 0..3 in r0, NOT a conn pointer. 0x5E9C6/0x5EA24 return 0 immediately for r0>3 (0x5E9CA, 0x5EA28). Nothing dereferences r0. **No conn is needed; pass r0=0** (channel 0). No scratch conn at 0x212200 required.
- State they read/write (all absolute): [0x203895] mode byte (idle 1), [0x203899] (`&= ~(1<<ch)`, 0x5E9E4), [0x203898] active-channel mask (idle 0; mode-0 path sets bit ch at 0x5E3C4, 0x5E3CC clears it), [0x20266C..F] routing/rate (idle d2 00 04 00), [0x203880] (idle 0x01, see 6.3).
- Call mechanics from the hook: callee clobbers r0-r3, ip, lr; the hook needs r1 (out ptr), r2 (OCF) and lr preserved, so the stubs `push {r1,r2,r4,lr}` / `pop`, call via `ldr r3,=addr|1; blx r3`, reload ip afterwards. Stack use is 16 bytes plus the ROM callee frames (small). Stubs restore [0x203895]=1 after return.
- ROM callees 0x7B8AC/0x7B888 use 0x45EE (`mrs primask; cpsid i`) and 0x45F6 (restore); harmless in a command context.
- Side effect to clean up: a successful T11/T12 leaves channel 0 marked active ([0x203898] bit0) and programs the PCM regs. Run T13 afterward (it clears the bit via 0x5E3CC and un-enables) before anything else, and power-cycle if unsure.

### 6.2 Stub specs (same hook, slot 27, same sentinel protocol; zero 0x212100..0x21211C = 8 words first)
All use BEFORE 0xB1F000NN @0x212100, MID 0xC0DE00NN @0x21210C, AFTER 0xA7F000NN @0x212104, return value/old value @0x212108.
- **T11 (NN=0B)**: [0x203895]=0 ; MID ; `0x5E9C6(0)` (full PCM start: `[0x350034]|=2`, 0x7B8AC(0,0) RMW of [0x351094], 0x5E26A(0)) ; return value @0x212108 (expect 1) ; [0x203895]=1 ; AFTER. `dff850c0144bccf80030bff34f8f16b5124c00232370dff83cc0114bccf80c30bff34f8f00200f4b9847dff828c0ccf8080001232370bde81640dff818c00a4bccf80430002a01d16bf633b80c2a6bf625b80000002121000b00f0b1953820000b00dec0c7e905000b00f0a7` (108 bytes)
- **T12 (NN=0C)**: same wrapper but calls only `0x5E26A(0)` (callable standalone: channel in r0 only; return value is garbage). Skips the 0x350034 and 0x7B8AC parts. `dff850c0144bccf80030bff34f8f16b5124c00232370dff83cc0114bccf80c30bff34f8f00200f4b9847dff828c0ccf8080001232370bde81640dff818c00a4bccf80430002a01d16bf633b80c2a6bf625b80000002121000c00f0b1953820000c00dec06be205000c00f0a7` (108 bytes)
- **T13 (NN=0D)**: same wrapper, calls `0x5EA24(0)` (PCM stop: `[0x350034]&=~2`, 0x7B888(0), 0x5E3CC(0)) with mode forced to 0 so it takes the PCM branch not I2S. Use as cleanup after T11/T12. `dff850c0144bccf80030bff34f8f16b5124c00232370dff83cc0114bccf80c30bff34f8f00200f4b9847dff828c0ccf8080001232370bde81640dff818c00a4bccf80430002a01d16bf633b80c2a6bf625b80000002121000d00f0b1953820000d00dec025ea05000d00f0a7` (108 bytes)
- **T14 (NN=0E)** ordering replica, no ROM calls: saves old 0x3200B8 @0x212118 and old 0x320078 @0x212108 ; `0x3200B8=0xC0` ; MID1 `0xC0DE000E` @0x21210C ; READ 0x320078 -> @0x212110 ; MID2 `0xC0DF000E` @0x21211C ; WRITE 0x320078=0x0D0D0D0D ; readback @0x212114 ; restore old 0x3200B8 ; AFTER. Diagnosis: no MID1 = the B8 store itself hangs; MID1 not MID2 = 0x320078 read hangs after enable; MID2 not AFTER = the 0x320078 write hangs. `dff868c01a4bccf80030bff34f8f10b44ff44814d4f8b830ccf81830a36fccf80830c023c4f8b830bff34f8f114bccf80c30a36fccf810300f4bccf81c304ff00d33a367bff34f8fa36fccf81430dcf81830c4f8b83010bc084bccf80430002a01d16bf626b80c2a6bf618b8002121000e00f0b10e00dec00e00dfc00e00f0a7` (128 bytes)
- **T15 (NN=0F)** read-only monitor of the PCM block 0x5E26A really touches (0x351000: +0x00 @..08, +0x20 @..10, MID, +0x2C @..14, +0x08 @..18). Cheap, run it before T11. `dff840c0104bccf80030bff34f8f0f480368ccf80830036accf810300c4bccf80c30c36accf814308368ccf81830094bccf80430002a01d16bf63bb80c2a6bf62db80000002121000f00f0b1001035000f00dec00f00f0a7` (88 bytes)
Install each with the unchanged slot-27 hook (value 0xBFB2F194 @0xD006C, target 0x0001F486 @0x31006C, bit 27 of 0x310204). Max stub 128 bytes (ends 0x212200). Nothing loops. Worst case is a BT-core reset.
Source: scratchpad bis/bis2.S (build as in Addendum 5, -DT=<11..15> -DN=<11..15>).
Recommended order: T15, T14, T12, T13, T11, T13.

### 6.3 What 0x5E26A does with 0x320078 / 0x3200B8 (answers Q3) - the premise needs correcting
0x5E26A(ch) in mode-0 order (with [0x203898]==0 at idle, so it takes the 0x5E2CA "first channel" branch):
1. Builds a PCM config word r4/r2 from [0x20266C] (routing/rate bits) and [0x20266D] (0x5E2CA..0x5E33C).
2. `movs r0,#0xC0 ; bl 0x7758` -> **0x7758 is just `str r0,[0x320000+0xB8]` then `b 0x7346`, and 0x7346 is `bx lr`.** So 0x3200B8=0xC0 is a plain store. There is NO poll, grant wait or handshake in 0x7758. (0x7762 is the sibling for 0x3200BC.) So the B8 write cannot itself spin; it can only matter by what it enables.
3. Back to 0x5E28C, then the register programming: `str [0x351020]` (0xF<<4ch), `str [0x351008+8ch]=0`, then
4. **`0x320078 = 0x0D0D0D0D` is conditional**: `ldrb [0x203880]; lsls #31; bne skip` (0x5E39A..0x5E3A6). At idle [0x203880]=0x01, so the write is SKIPPED. [0x203880] is read only here (no ROM writer); it is a static config flag (likely set by the vendor patch/init to say the clock is preconfigured). It is a pure WRITE, never a read or RMW. So at idle the mode-0 path does not touch 0x320078 at all.
5. Then `[0x351000+0x2C]=rate bits`, and `[0x351000]=config` (the PCM block enable, 0x5E3BA).
Revised hypothesis: if 0x3200B8=0xC0 is a clock/PCM-block enable, the accesses it gates are the later 0x351000-block writes (+0x20, +0x08, +0x2C, +0x00), not 0x320078. T15/T12 test those. Isolated reads of 0x351094 survived at idle, so the 0x3510xx block is bus-reachable without the B8 enable; the lethal condition would then be a WRITE or a state-dependent response. Grant failure on RM2 is possible but no grant mechanism is visible in ROM, so it would have to be a hardware-side stall (PCM block's clock source, the 0x3200B8 domain, absent on CYW43439 where PCM pins are not bonded/used).
Also note 0x5E9C6 mode 1 (I2S, the idle default, [0x203895]=1) never calls 0x5E26A: it uses 0x5E584 (0x352000 block). So at idle the REAL routing-0 start would run the I2S path, not T11's forced mode 0. T11/T12 test mode 0 only because the coordinator asked; a faithful in-link test is T11 with [0x203895] left at 1 (variant: remove the strb to 0x203895 -> calls 0x5E584 via 0x5E9C6). Offer that as T16 if T11-T13 are clean (trivial edit: delete the first strb in the wrapper).


## Addendum 7 - nconn poke (peer-free real SCO conn), fix package (sonnet-5-5, static)

Context: T0-T16 all survived at idle -> only in-link context is lethal.

### 7.1 NCONN POKE: yes, it reaches 0x65AF2 with a genuine ROM-built conn
**Address.** `*0x201F1C` = **0x209DB4** at idle (RAM dump). The state byte is therefore at **0x209E64** (idle 0x09; verified). The board can confirm: BTRD 0x201F1C (ptr, expect 0x209DB4), then BTRD ptr+0xB0. Pointer is a static-looking BSS address; re-read it before poking.

**tbb decode (0x7D6A4, entries `0b 04 04 0b 0a 0a 0a`, target = 0x7D6A4 + 2*byte).**
| state byte | r4 (nconn) |
|---|---|
| 0, 3, >=7 | 0 |
| 1, 2 | 3 if `[0x20264C]&2` else 1. Idle [0x20264C]=0x40 so **1** |
| 4, 5, 6 | **1** |
Then the gate at 0x7D6BA: `[0x2025A6+8]=8 > 2` and `[+9]=8 > 2` both hold at idle, so it proceeds to 0x7D4FA(mode, nconn=1).

**Which value to poke: 0x04 (preferred; 5 equivalent).** The byte is also read by the link-start code and the stop path via 0x146BC (0x65AFA in 0x65AF2, 0x66112 in 0x66104, 0x65940, 0x38DF4/0x38E00, 0x42422, 0x42704, 0x7B068). In 0x65AF2 (fp) it is compared with 1,2 (0x65C46: writes [0x202E7C]=0xF0 + extra 0x38B1C at 0x65C80) and with 6,7 (0x65C74). Values 4,5 and idle 9 all take the same path there. The only 4/5-vs-9 difference found: 0x38DF4/0x38E00 early-return for state 4/5 (skips filling a descriptor [r4+8/+0x18/+0x1C/+0x1E]) in a setup helper; 0x7B068 treats 0 specially; 0x42422/0x42704 test ==1. Avoid 1,2,6,7 (they change the link-start path). Also avoid leaving it poked: 0x14736 transitions / 0x14C1E-style readers expect the real bring-up state. **Restore 0x09 immediately after the Write_Loopback_Mode command returns.**

**Downstream with nconn=1 (0x7D4FA, preconditions: scan shadow bits clear i.e. `0x0C1A{00}` already sent, as done):**
1. 0xF7DE(0) allocs the fake ACL (handle 6, already observed), 0x4143A emits the ACL Connection_Complete (already observed).
2. Loop iter 0: builds an `0x396B4` request on the stack: tx/rx bw 0x1F40 (8000), voice 0x0060, latency 4, retrans 0xFF, **packet types 0x0004 (HV3)**. In 0x396B4, `tst r6,#0x3F8` is 0 so it takes the **legacy SCO** branch (0x3973C: `tst r6,#7` ok, bw==0x1F40 ok) -> 0x395DA(…,r3=0). Succeeds unless the 3 SCO structs are exhausted (return 0x0A) -> conn built, ptr at [sp+0x14]. NOTE: 0x7D4FA does not check the return code; on failure it would use an uninitialised ptr. Idle has 3 free conns, fine. Do not run it twice without `0x1802{00}` between.
3. It then sets conn fields (+0xBE=6, +0xD0 &= ~0x4000 (SCO not eSCO), +0xD7 = ACL idx, +0xE4 |= 0x800000), calls 0x30314; if ==1 it emits the Synchronous_Connection_Complete via 0x41BBE. **Expect a Sync_Conn_Complete event now** (this is the discriminator that was missing).
4. `0x7D5E2: cbz r4` on the first iteration -> **`bl 0x65AF2` at 0x7D5F6 with r0 = the new conn**, then `[0x203C84]=conn`. The Setup_Sync/LMP/state-4/0xA event path is bypassed entirely.
No other state needs poking: the fake ACL is enough (0x396B4/0x395DA only need the ACL pointer and a free SCO conn; 0x65AF2 reads the conn, the routing byte [0x20266E] and fixed tables 0x2062F4/0x20636C/0x2063E4/0x20645C).

**What it does and does NOT test (important).** 0x7D4FA stores [0x204460+0x38]=0x0A at entry and it stays 0x0A during 0x65AF2. At 0x65C10 the PCM start is `ldr [0x38]; cmp #0xa; … blne 0x5E9C6`, so **the PCM START is SKIPPED in this repro**. Also the 0x66104 PCM stop that precedes 0x65AF2 in the real path (0x39D42) is not called. What it DOES exercise: everything else in 0x65AF2: the 0x208D9C+0x138 hook, 0x398F8, routing copy into e4 bits[26:24], 0x619BE, **0x67184 (0x318Dxx stores), 0x389B0 (0x318D00/04), 0x38B1C**, the state-dependent branches. Then **`0x1802{00}`** runs 0x7D602 -> 0x66104(conn) for each in-use SCO conn = the PCM STOP (0x661C6 when routing==0) and the rest of teardown in context, plus 0x3933E and the Sync-lost style event 0x41622.
Interpretation:
- Reset right after `0x1802{01}` (poked): the lethal access is in 0x65AF2 minus PCM start: suspects (e), 0x38B1C, 0x619BE, the hook -> bisect with T8/T9-style single stubs on those.
- Survives `{01}`, resets on `0x1802{00}`: PCM STOP (or 0x3933E/teardown) is lethal in-context.
- Survives both: PCM START / wake handshake / LMP-accept context (the one real-link-only piece) is the culprit; then patch [0x204460+0x38]... see 7.2.
- To also exercise PCM START peer-free: after the poke is accepted and a conn exists, a stub could call 0x65AF2(conn) a second time with [0x204460+0x38] forced to 0 (changes `cmp #0xa` to take the start) - T-stub style: set [0x204460+0x38]=0, call 0x65AF2(conn=[0x203C84]) from the hook, restore to 1. That is the exact in-context PCM start. (conn pointer is in [0x203C84] after the loopback run.) This is the closest peer-free reproduction of the real failing call.
- Routing test: write `[0x20266E]` bits[5:3]=1 (i.e. |= 0x08, clear 0x30... set the field to 1) BEFORE `{01}`; 0x65BB2 then copies routing 1 into e4 bits[26:24] and both the start (0x65BFA) and stop (0x661BE) are skipped even without the 0x0A trick. Read conn+0xE4 (SCO conn k at 0x2066CC+0x150*k, e4 at +0xE4, so conn0 = 0x2067B0) and check (e4>>24)&7.

Side effects of spoofing: the byte is only consulted by the readers listed above; with 4 the only in-path divergences are the 0x38DF4 early-return and nconn. 0x7D65A does not write it. Restoring 0x09 right after `{01}` keeps the coex/bring-up machinery unaware. A transition callback firing while it is 4 (0x14736 -> 0x146ca action table: value 1->0x43F40, 2->nothing, 9->0x442B6) is not driven by the byte value itself, only by explicit 0x14736 calls, so low risk. Power-cycle to recover.

### 7.2 Fallback (only if the poke does not reach 0x65AF2)
SCO conns are STATIC (3 x 0x150 at 0x2066CC), so nothing needs to be allocated; fabricate in place on conn0: +0xD0 = 0x1000 (in use; add 0x2000 only if negotiating), +0xD2 = handle, +0xD7 = ACL index (the loopback ACL, returned by 0xF7DE(0), observed handle 6), +0xE4: state bits[12:8]=4 (0x400), slot idx bits[19:18]=0, routing bits[26:24] as wanted, +0xBE=6. The ACL must be a real pool entry (0xEE4A([+0xD7]) deref), which loopback `{01}` provides. Then `0x3DB1E(conn,0xA)` -> 0x3C56C -> 0x39D9E (SCO: 0x3B776) or direct 0x65AF2(conn). The stack/queue pointers touched are the globals above; no per-conn buffers are required at link start. A null-deref would show up as a HardFault/MemManage captured by the 004 capture stubs (slots 20-26: fault marker/regs nonzero, core keeps running); a bus-hang reset shows NO capture and BT core registers return to reset values (ROM state restored, patchram bitmap 0x310204 back to default). Superseded by 7.1.

### 7.3 FIX PACKAGE
**(a) routing=HCI.** Before Setup_Sync send vendor `0xFC1C` (Write_SCO_PCM_Int_Param) with params **`01 02 00 00 00`** (routing=1 HCI, PCM rate 2, then zeros). 0xFC6D (Write_I2S_PCM_Interface_Param, 0x12688) is NOT needed: it only writes [0x20266C+3]/rate bits and does not gate PCM start. Confirm latched: BTRD 0x20266E, bits[5:3] must be 1 (byte & 0x38 == 0x08); and after the link starts, SCO conn e4 (conn0 0x2067B0) `(e4>>24)&7 == 1`. If 0, routing was not latched before 0x65BB2 ran. Both 0x65BFA (start) and 0x661BE (stop) test `e4 & 0x7000000` and skip PCM when nonzero. Caveat: untested on hardware with a peer; if it still resets, the culprit is not the PCM start/stop.
**(b) two no-op slots - CORRECTION of Addendum 4.** Addendum 4 gave a wrong dword for the PCM START: **0x5E9C6 is not dword aligned** (dword at 0x5E9C4 = `87 bd 10 b5`; tail of the previous function + our `push {r4,lr}`), so patching target word 0x17A71 would corrupt the previous function. The PCM STOP at 0x5EA24 is aligned and the Addendum 4 values for it are correct. Correct pair:
- **PCM START: patch the dword at 0x5E9C8** (bytes `04 46 03 28` = `mov r4,r0; cmp r0,#3`) -> `10 bd 03 28` = `pop {r4,pc}` straight after the original `push {r4,lr}` at 0x5E9C6 (returns immediately; r0 left as the channel, caller ignores it at 0x65C16). Value dword **0x2803BD10**, target word **0x17A72** (0x5E9C8>>2). Slot **28**: value @0xD0070, target @0x310070.
- **PCM STOP:** dword at 0x5EA24 `10 b5 04 46` -> `00 20 70 47` (movs r0,#0; bx lr). Value dword **0x47702000**, target word **0x17A89**. Slot **29**: value @0xD0074, target @0x310074.
- Slots 28/29 chosen to leave 27 (the bisect hook) and 20-26 (capture) alone. Install order: write both value dwords, then both target words, then read-modify-write 0x310204 OR (1<<28)|(1<<29). Verify by BTRD of the ROM address through patchram is not possible; verify by function: after install, `0x1802{00}`/a real link no longer touches [0x350034] (read 0x350034 stays 0xFFFF).
- Effects: covers 0x65C16 start, 0x661C6 stop in 0x66104 and the loopback teardown. Does NOT cover the I2S branch's 0x5E584 (reached only via 0x5E9C6, so it is skipped too) - good.


## Addendum 8 - bisect ladder INSIDE 0x65AF2 for the nconn-poke repro (sonnet-5-5, static)

Premise: poke repro resets 3/3 with the PCM start skipped ([0x38]==0x0A) and no pre-0x65AF2 PCM stop, so the lethal access is routing-independent and inside (or around) 0x65AF2.

### 8.1 Early-return mechanism and safety
- **Common epilogue (unconditional)**: ROM 0x660FE = `add sp,#0x1c ; pop.w {r4-r8,sb,sl,fp,pc}`; it matches 0x65AF2's frame (push 9 regs, sub sp 0x1C), so a jump to it from any point where sp is at the base frame returns cleanly. Every RP below is a Thumb-2 16-bit `b 0x660FE` (T2 branch, +-2KB) that replaces ONE HALFWORD at an instruction boundary; the neighbouring halfword in the same dword is kept (value dwords below already contain it). No 2-slot patches, no 4-byte patches.
- **Alignment**: patchram replaces whole aligned dwords. Each RP lists the dword address it replaces (target word = dword>>2) and the original neighbour bytes it preserves. RP0 sits at 0x65AF2, which is NOT dword aligned: the dword is 0x65AF0 = `10 bd | (push.w first hw)`; the preserved half is `pop {r4,pc}` of the previous function. The new dword keeps `10 bd` and replaces the push.w first halfword with `70 47` (bx lr) - the push.w second halfword is never executed. RP2 (0x65B56), RP5, RP9, RP11 etc. replace the SECOND halfword of their dword for the same reason. None of the sites is inside an IT block (checked) and no branch targets 0x65xx+2 inside a replaced pair.
- **Is an early return safe for 0x7D4FA**: yes. 0x7D4FA calls `bl 0x65AF2` at 0x7D5F6 with r0=conn, then only does `ldr r0,[sp,#0x14]; str r0,[fp]` ([0x203C84]=conn) and continues the loop (r5=1, ends) -> returns 0 -> Write_Loopback_Mode completes and [0x38] gets the mode. The result of 0x65AF2 is ignored. The SCO conn is left half-started (in-use flag, e4 routing copy depends on the RP). **After a surviving RP do NOT send `0x1802{00}`** (0x7D602 -> 0x66104 teardown on a half-started conn is itself a new test); power-cycle instead, or run the teardown only as a deliberate second experiment.
- **Install**: enable ONE bit at a time. All value dwords and target words can be pre-written; only the bitmap bit selects the RP. Slot s: value @0xD0000+4s, target @0x310000+4s, enable = bit (s%32) of the dword at 0x310204+4*(s/32) (so slots 32-47 are in the dword at 0x310208; assumes the 128-entry layout seen so far - verify BTRD 0x310208 reads 0 before use; if the second bitmap dword does not exist use only RP0-RP2 + reuse slots 30/31 by rewriting). Leave 20-29 alone. Sequence per run: BTWR 0x209E64=4, enable the RP bit, send `0x1802{01}`, BTWR 0x209E64=9, check for the reset, power-cycle, clear the bit.

### 8.2 Ladder in execution order (VALUE / TARGET word / slot). "Executed" = suspects completed before the early return.
| RP | return point | executed before it | dword @ | VALUE | TARGET | slot |
|---|---|---|---|---|---|---|
| RP0 | 0x65AF2 entry (`bx lr`) | NONE of 0x65AF2 (0x7D4FA, 0x396B4, conn build, 0x30314, 0x41BBE all ran) | 0x65AF0 | 0x4770BD10 | 0x196BC | 30 |
| RP1 | 0x65B50 | 0x146BC, hook [0x208D9C+0x138] (zero at idle -> not called) | 0x65B50 | 0xF7D3E2D5 | 0x196D4 | 31 |
| RP2 | 0x65B56 | + 0x398F8 | 0x65B54 | 0xE2D2FED1 | 0x196D5 | 32 |
| RP3 | 0x65BC0 | + routing copy into e4 (0x65BB2..BC) | 0x65BC0 | 0x00E0E29D | 0x196F0 | 33 |
| RP4 | 0x65BD4 | + 0x619BE | 0x65BD4 | 0xF001E293 | 0x196F5 | 34 |
| RP5 | 0x65BDA | + 0x67184 (0x318D10/58/1C/98 zero-fills) | 0x65BD8 | 0xE290FAD5 | 0x196F6 | 35 |
| RP6 | 0x65BF6 | + 0x389B0 (0x318D00/04) | 0x65BF4 | 0xE282FEDD | 0x196FD | 36 |
| RP7 | 0x65C40 | + PCM test block (start skipped, e4|=0x200000 at 0x65C24) | 0x65C40 | 0xFFA8E25D | 0x19710 | 37 |
| RP8 | 0x65C68 | + 0x5AB94 (cond.) + 0x38B1C #1 | 0x65C68 | 0x0F01E249 | 0x1971A | 38 |
| RP9 | 0x65CA6 | + 0x38B1C #2 (fp=4 path: via 0x65C94) | 0x65CA4 | 0xE22AFF3B | 0x19729 | 39 |
| RP10 | 0x65CAC | + 0x5A1CC | 0x65CAC | 0x00E4E227 | 0x1972B | 40 |
| RP11 | 0x65CBA | + 0x38DA6 #1 | 0x65CB8 | 0xE220F876 | 0x1972E | 41 |
| RP12 | 0x65CC8 | + 0x38DA6 #2 | 0x65CC8 | 0x00E4E219 | 0x19732 | 42 |
| RP13 | 0x65CE8 | + 0x385C0, 0x385E6 (pair #1) | 0x65CE8 | 0x4632E209 | 0x1973A | 43 |
| RP14 | 0x65D02 | + pair #2 | 0x65D00 | 0xE1FCFC72 | 0x19740 | 44 |
| RP15 | 0x65F20 | + 0x398C0, 0x663EE (schedule slot program, 0x65F00 path) | 0x65F20 | 0x00C3E0ED | 0x197C8 | 45 |
| RP16 | 0x65F94 | + 0x599F6/0x5B534 (cond.), 0x664C2, 0x385EA, 0x670CE | 0x65F94 | 0x0069E0B3 | 0x197E5 | 46 |
| RP17 | 0x66062 (shared tail entry) | everything in 0x65AF2 up to the tail; NOT 0x66062 (0x66BCA, buffer allocs 0x5AEE6, and the conditional 0x6593A / 0x38F5A wake-chain at the end) | 0x66060 | 0xE04CFDB4 | 0x19818 | 47 |
Notes: RP1 is expected to behave exactly like RP2-minus-0x398F8; the hook slot is empty at idle so RP1==RP0+reads. RP15-RP17 are on the likeliest branch: after 0x65D66, `[0x203978]=0` and [0x204460+0x38]=0x0A!=2 so the code tests `[ACL+0x133]&2`; a zeroed fake ACL gives bit clear -> `beq 0x65E86 -> 0x65F00` (RP15/16 path). If the board sees RP15 never reached (reset between RP14 and RP15, or the other branch 0x65D8A..0x66062 taken), the alternative branch has the same calls (0x398C0, 0x663EE, 0x664C2, 0x385EA, 0x670CE) at 0x65D94..0x65DE0; same method.
Interpretation: first RP that resets => lethal access between the previous surviving RP and it. If everything up to RP17 survives and the reset only appears with no RP, the culprit is in the tail 0x66062..0x660F0 (0x66BCA, 0x5AEE6 allocations, 0x6593A) or the post-return state (e.g. the half-started conn being scheduled later, 0x392AA etc.).
Verification notes: RP dwords were built from the ROM bytes; each new halfword is `0xE000|((0x660FE-(A+4))>>1)`. Please re-read the preserved neighbour halves if the dump differs from the running ROM.

### 8.3 If RP0 STILL resets (culprit outside 0x65AF2): second ladder in 0x7D4FA
Same technique, epilogue **0x7D5EE** (`add sp,#0x1c; movs r0,#0; pop.w {...pc}`, unconditional). Points, in order:
| OP | return point | executed | dword @ | VALUE | TARGET | slot |
|---|---|---|---|---|---|---|
| O0 | 0x7D592 | ACL alloc 0xF7DE, 0x4143A, **0x396B4 (SCO conn built)** | 0x7D590 | 0xE02CF891 | 0x1F564 | 48 |
| O1 | 0x7D5CA | + conn field writes, **0x30314** | 0x7D5C8 | 0xE010FEA5 | 0x1F572 | 49 |
| O2 | 0x7D5E0 | + **0x41BBE** (Sync_Conn_Complete event) | 0x7D5E0 | 0xB144E005 | 0x1F578 | 50 |
RP0 vs O2 differ only by the call into 0x65AF2 itself. If O0 resets: suspect 0x396B4/0x395DA/0x394AE/0x3959A (SCO struct init, 0x3959A returns [conn+0xD6]) - bisect inside 0x395DA the same way. If O0 survives but O1 resets: 0x30314 (a baseband/slot-reserve check) is lethal; if O1 survives and O2 resets: the event emit 0x41BBE (HCI event send; unlikely lethal). Also consider the reset being a DEFERRED consequence: a scheduled/in-use SCO conn (flags 0x1000|0x2000) with a baseband timer firing ~100 ms later even with no 0x65AF2 work; RP0 resetting while O0 survives would implicate exactly that, and then the conn must be freed (0x3933E) before leaving - add an RP0-variant that calls nothing but then sends `0x1802{00}`.


## Addendum 9 - ROOT CAUSE FOUND: the "reset" is a deliberate software assert (SCO buffer pool never initialised) (sonnet-5-5, static)

Bisect: RP1 survives, RP2 (after 0x398F8) resets. Analysis of 0x398F8 and everything under it.

### 9.1 What 0x398F8 is
`0x398F8(conn)` = **allocate the SCO conn's two data buffers** from a dedicated buffer pool.
- Call site 0x65B52: r0 = conn. [conn+0x5C] (tx buffer ptr) and [conn+4] (rx buffer ptr) are filled by `0x5AEE6(size)`, sizes from `0x398C0(conn, kind)` = `((base+3)&~3 + 0x10) * mult`, base 0x140 (kinds 0,1) or 0xF0 (kinds 2,3), mult = bytes at 0x2039A4 (idle `04 03 03 03`) -> ~0x540 and ~0x3F0 bytes (via helper 0x67176).
- Success path: e4 &= ~0x100000, `0x28F04(conn[0],7)` (cancel the retry timer slot in table 0x20592C), return 0.
- Designed failure path (alloc returned 0): clears [conn+0xE0], e4 |= 0x100000 ("no buffers"), starts a retry timer via `0x28EB4(conn[0],7,0x50)`, schedules the pool-wait event via 0x5EEDC(0x202E8C), returns 7.
- It makes no peripheral accesses itself. Memory it touches: [conn+0x5C],[conn+4],[conn+0xE0],[conn+0xE4],[conn+0], [0x2039A4..7], timer table 0x20592C.., [0x202E8C]. Deeper calls: 0x398C0, **0x5AEE6** (allocator), 0x28F04, 0x28EB4, 0x5EEDC (-> 0x1797A, 0x45EE, 0x7B9FE, 0x17B50, 0x45F6).
- Classification: **NOT an unclocked-HW access, NOT a wake/clock/PMU/baseband program, NOT a spin.** The reset is a firmware **fatal-error assert inside the allocator**, i.e. a software-initiated watchdog reset.

### 9.2 The lethal instruction
`0x5AEE6(size)` (allocator front end): if the pool is not set up it does not return failure, it asserts:
```
5AEEA ldr r0,=0x2082B0 ; ldr r0,[r0,#4]  -> [0x2082B4] (pool block ptr)
      cbz  -> 0x5AF06: r4=1             (pool block missing)       <== our case
5AEF4 ldr r0,[0x203528+8]; cbz -> r4=2  (pool table ptr missing)
      else 0x5ADEA(size) first-fit; fail -> r4=4 (exhausted)
5AF0C ldr r1,=0x80005500 ; movs r0,#0x18 ; bl 0x9736   (log the error)
5AF14 mov r1,r4 ; movs r0,#0x13 ; bl 0x1017E           ([0x2048B0+0x13*4] |= r4, error bitmap)
**5AF1C bl 0x5ED6**                                     <== THE LETHAL INSTRUCTION
```
`0x5ED6` = firmware panic/reset: `[0x329008]=0; [0x329000]=2; [0x32900C]=0; [0x329008]=3; b .` = it (re)arms the 0x329000 watchdog with reload 2 and spins in a one-instruction loop (0x5EE6). That explains everything observed: the CPU is "active" until ~0.7 ms before the reset, the 0x329000 WDT-disable BTWR did not help (the panic re-arms it itself), no NMI/fault stub ever fired, hard reset with no capture, reset ~7 ms after state 4 (immediately when LMP_accepted runs the link start), "hang vs reset" ambiguity, and identical behaviour in the loopback poke repro. (Capture stub target 0x5ED4/0x5ED8 sat right on this routine.)
Why the pool is missing: pool init `0x5AC1C` (called once from the task init at 0x5AC7E) is:
```
r0=[0x202598]; if 0: return (pool disabled)
if [0x2082B4]!=0: return
size=(r0+3)&~3; [0x202598]=size
blk=0x17856(size+0x1B0) (heap alloc); [0x2082B4]=blk
0x8216A(blk, size+0x190) ; [0x2082B8]=blk ; [0x2082B0]=size ; [0x203528+8]=blk+size+0x20
```
[0x202598] (pool payload size) is **0 at idle**, nothing in ROM or the vendor patch RAM writes it (no literal refs in ROM except 0x5AC1E/0x5AED8, none in the 0xD0000 dump), so the pool is never created: [0x2082B0..BC] are all zero in the idle dump. On any firmware that does SCO/eSCO the config must provide [0x202598] before boot; this blob does not. **That is the real cause of pico-sdk#1461 (any SCO link-up => assert => reset).** The PCM/I2S/wake/baseband theories were all wrong; PCM no-op patches and routing=HCI are irrelevant.

### 9.3 Fix
(a) **Skipping the 0x398F8 call is NOT safe**: it supplies the buffers 0x65AF2 hands to 0x663EE/0x664C2/0x670CE ([conn+4], [conn+0x5C], sizes from 0x398C0); skipping leaves null pointers and the data path would fault/produce no audio.
(a2) NOP'ing only the panic call (diagnostic D1): patch dword at 0x5AF1C (`bl 0x5ED6`) -> two NOPs. Then the allocator returns 0, 0x398F8 takes its designed no-buffer path (returns 7, retry timer) and 0x65AF2 continues WITHOUT buffers (it ignores the result), so expect either survival without audio or a hard fault with captured regs. Use only as confirmation. Slot **50**: value **0xBF00BF00**, target **0x16BC7** (@0xD00C8 / @0x3100C8). Original dword `aa f7 db ff`.
(b) **Real fix: lazy pool init at first allocation.** Make the allocator create the pool when it finds it missing. Patch the aligned dword at 0x5AEE8 (`mov r1,r0 ; ldr r0,=0x2082B0` = bytes `01 46 15 48`, entry 0x5AEE6 `push {r4-r6,lr}` is unaligned so we hook the next aligned dword) with `b.w 0x212600`: slot **51**, value **0xBB8AF1B7**, target **0x16BBA** (0x5AEE8>>2) (@0xD00CC / @0x3100CC). Stub at **0x212600** (56 bytes, built for pool size 0x1000; scratch RAM, written first):
`08 49 09 68 49 b9 03 b4 07 49 0a 68 12 b9 41 f2 00 02 0a 60 05 4b 98 47 03 bc 01 46 04 48 df f8 14 c0 60 47 b4 82 20 00 98 25 20 00 1d ac 05 00 b0 82 20 00 ed ae 05 00`
= if [0x2082B4]==0: push {r0,r1}; if [0x202598]==0 set it to 0x1000 (change the movw immediate `41 f2 00 02` for other sizes); `blx 0x5AC1C` (pool init: heap alloc + table init); pop; then replays the two overwritten instructions (`mov r1,r0; ldr r0,=0x2082B0`) and `bx` back to 0x5AEEC. Only entered with r4-r6/lr already pushed by the original prologue, so lr and r1-r3 are free to clobber. Never loops. If the heap alloc (0x17856) fails the pool stays missing and the original assert fires as before.
Sizing: one SCO conn needs ~0x540+0x3F0 = 0x930 plus granule rounding; 0x1000 covers 1 conn, 0x2000 covers 3 (pool table is 0x32 blocks). Memory comes from the main heap via 0x17856; unknown free heap - if [0x2082B4] reads 0 after the first SCO attempt, lower the size.
Install order: write the stub bytes to 0x212600, then value @0xD00CC, target @0x3100CC, then set bit 19 (slot 51 -> bit 51-32=19) of the dword at 0x310208 (slot 51 is in the second bitmap dword). Verify first with the peer-free repro: BTWR 0x209E64=4; `0x1802{01}`; expect SURVIVE and the Synchronous_Connection_Complete (handle 1, linktype 0); afterwards BTRD 0x2082B4 (non-zero block), 0x2082B0 (free size), 0x203530 (table ptr) and restore 0x209E64=9. Power-cycle between experiments.
(c) **Peer-free pre-test without patchram (T17)**: a Read_RSSI hook stub that sets [0x202598]=0x1000 and calls 0x5AC1C once, writing [0x2082B4]/[0x2082B0]/[0x203530] to 0x212108/0x21210C/0x212110 (sentinels 0xB1F00011/0xA7F00011): bytes (108): `df f8 4c c0 13 4b cc f8 00 30 16 b5 12 49 41 f2 00 00 08 60 11 4b 98 47 df f8 34 c0 10 4b 58 68 cc f8 08 00 18 68 cc f8 0c 00 0e 4b 98 68 cc f8 10 00 bd e8 16 40 df f8 18 c0 0b 4b cc f8 04 30 00 2a 01 d1 6b f6 35 b8 0c 2a 6b f6 27 b8 00 00 00 21 21 00 11 00 f0 b1 98 25 20 00 1d ac 05 00 b0 82 20 00 28 35 20 00 11 00 f0 a7` (hook install as in findings/004 s7: slot 27, value 0xBFB2F194, target 0x0001F486, bit 27, stub at 0x212180, pre-zero 0x212100..0x212114). After T17 reads a non-zero [0x2082B4], run the poke repro with NO other patch: it should survive. Run T17 BEFORE the poke (the pool persists until reset). In production the library applies (b) at boot and no hook is needed.

### 9.4 Sub-bisect ladder (confirmation only; the instruction is already named)
Epilogue-style single-halfword patches, same conventions as Addendum 8 (preserved neighbour halfword in the same dword):
| id | point | slot | dword@ | value | target |
|---|---|---|---|---|---|
| SB0 | 0x398F8 entry, `bx lr` (replaces the push at 0x398F8) | 48 | 0x398F8 | 0x6DC54770 | 0xE63E |
| SB1 | 0x39906 (before the first `bl 0x5AEE6`): `pop {r4,r5,r6,pc}` (frame = 4 regs, valid here) | 49 | 0x39904 | 0xBD70FFDD | 0xE641 |
| SB2 | = D1: NOP the panic call | 50 | 0x5AF1C | 0xBF00BF00 | 0x16BC7 |
Expected: SB0 and SB1 survive (RP1-equivalent), SB2 survives the assert (reset gone) and may show a fault/no audio downstream. Slots 48-50 here reuse the numbers of the unused Addendum 8 O0-O2 ladder; do not enable both sets.


## Addendum 10 - shipping review of the lazy pool-init patch (slot 51) (sonnet-5-5, static)
Validated on hardware: lazy init at 0x5AEE8 works. Questions 1-5 for the shipped library.

### 10.1 Scratch RAM 0x212000-0x213000 is NOT safe as permanent stub storage
- The BT-core heap is a bump arena (0x17856): cursor [0x200564] = 0x217E70, limit [0x200568] = 0x220000 in the idle dump; heap base looks like 0x20A1C4 (stored next to them at 0x200578). 0x212000-0x213000 therefore lies BELOW the cursor, i.e. inside memory the firmware already allocated at boot (zero-filled at idle because those buffers are unused then, ~5 nonzero bytes in the page). It belongs to some firmware allocation that can become live (ACL/SCO/scan state). Our earlier transient use was fine; a permanent stub there is not.
- The arena's free tail (0x217E70+ -> 0x220000, 0x8190 = 33168 bytes at idle) is also unsafe: other runtime callers of 0x17856 (about 30 call sites) can take it, and our pool carve-out itself is taken from the cursor upward.
- **Recommended permanent location: patch RAM 0xD0000-0xD8000**, the region the chip already executes patch code from (vendor slots branch to 0xD0200..0xD0C44). ROM never touches it, only the host-downloaded patch. Put the 56-byte stub at **0xD7F00** (last 256 bytes of the 32 KB; the vendor image would have to be ~31 KB to reach it; the dump shows random power-up garbage there, not code). Install AFTER the vendor patch/HCD download, and sanity-check by reading 0xD7F00-0xD7FFF first. The stub is position independent (PC-relative literals only), same bytes as before.
- Patch values when relocated: slot 51 **value 0xB80AF07D** (`b.w 0xD7F00`), target word unchanged **0x16BBA** (0x5AEE8>>2). (Old 0x212600 value was 0xBB8AF1B7.)
- Caveat: if the host re-downloads/clears patch RAM later (e.g. a new HCD load), reinstall the stub. Also remember the stub (and all patchram) is lost on any BT-core reset: reinstall after a reset.

### 10.2 Allocator generality: 0x5AEE6 is the SCO/voice-buffer pool, and the hook is safe for every caller
- Pool = one module (ROM 0x58000-0x5B000, the voice/SCO audio task whose main loop is 0x5AC64). Struct at 0x2082B0: +0 free bytes, +4 block, +8 carve pointer; table of 50 entries (8 bytes: ptr, size|state<<24) at [0x203530].
- Three entry points: `0x5AEE6` = **asserting** alloc (our hook), `0x5AF2C` -> `0x5ADEA` = non-asserting alloc (returns 0), `0x5AF2A` -> `0x5AE7A` = free, `0x5AF28` = get free bytes.
- Callers of the asserting 0x5AEE6 (all 5): 0x39906 and 0x3991A (0x398F8: the two SCO conn buffers), 0x65ED6 and 0x65EE4 (0x65AF2: two 0x3E8-byte buffers when two SCO conns are active, [0x20399C]/+4), 0x6608C (0x66062 tail of 0x65AF2: [0x209A10+ch*4], 0x1A*[sched+0x53] bytes). ALL are inside the SCO link-start path, so the first call can only be an SCO allocation and the stub always creates the pool on a legitimate SCO request.
- Safety for every caller: the stub is entered after the original prologue `push {r4,r5,r6,lr}` (at 0x5AEE6) has run, with r0 = size. It uses only r1,r2,r3,ip (all caller-clobbered under AAPCS and already clobbered by the original body, which does `mov r1,r0`), preserves r0 via push/pop (8-byte-aligned stack), replays the two overwritten instructions and returns to 0x5AEEC regardless. When the pool exists ([0x2082B4]!=0) the stub costs 3 instructions and does nothing else. The only 0x5AEE6 path that changes is "pool missing", which previously ended in the panic.
- Side effect to be aware of: the 12 non-asserting callers of 0x5ADEA (0x58BBC..0x5A0A6 voice-module code) previously always got 0 (no pool); once the pool exists they can allocate from it. They are in the same voice module and run only after SCO/voice activity starts (pool is created lazily at the first SCO allocation), so this is the intended design, not interference.
- Heap carve is permanent and only done once per boot (arena never frees). 0x17856 failure logs and returns 0 (no panic): then [0x2082B4] stays 0 and the original assert fires as before, so exhaustion falls back to today's behaviour.

### 10.3 Pool size to ship
- Per conn: tx buf (kind 1) (0x140+0x10)*3 = 0x3F0 and rx buf (kind 0) (0x140+0x10)*4 = 0x540 -> **0x930 (2352 B)**; the 0x66062 tail adds 0x1A*n (small); a second concurrent SCO conn adds another 0x930 plus 2x0x3E8 (2000) for the pair buffers. Pool carve = size + 0x1B0 (table + header).
- 0x1000 (validated, 1 conn) leaves ~1.7 KB spare; **recommended ship size 0x1800 (6144 B)**: 1 conn plus margin and the pair-buffer case, costs 0x19B0 = 6.5 KB of the ~33 KB free arena (permanent, once, only after the first SCO). 0x2000 (3 conns, carve 0x21B0 = 8.6 KB, 26% of the free arena) is fine for the heap on an idle chip but spends more than a single-headset product needs; take it only if multiple simultaneous SCO links are wanted.
- movw immediates inside the stub (`41 f2 00 02` at stub offset 0x0E for 0x1000): **0x1000 = `41 f2 00 02`; 0x1800 = `41 f6 00 02`; 0x2000 = `42 f2 00 02`.** Full stub bytes with 0x1800:
`08 49 09 68 49 b9 03 b4 07 49 0a 68 12 b9 41 f6 00 02 0a 60 05 4b 98 47 03 bc 01 46 04 48 df f8 14 c0 60 47 b4 82 20 00 98 25 20 00 1d ac 05 00 b0 82 20 00 ed ae 05 00`
(the pool table of 50 entries is the real limit on count, not bytes.)

### 10.4 Buffer lifecycle: freed, and the pool self-resets, so repeated calls do NOT leak
- Free paths: `0x392AA(conn)` frees [conn+0x5C] (unless it is the embedded rx+0x21C alias, 0x39298) and [conn+4] via 0x5AE7A and nulls both; reached from conn release `0x3933E` (called from the SCO state machine 0x3C47C/0x3D700/0x3D738 = real disconnect/failure, and from the loopback teardown 0x7D602 via 0x7D630), from `0x392E4` (free all 3 conns, called at 0xEEA0 reset-style paths) and from 0x7D5E4. `0x66104` (SCO stop, runs at every link stop/start and teardown) frees [0x209A10+ch*4] (0x66136) and the pair buffers at 0x661E8/0x661FE.
- Allocator behaviour: allocations reuse a freed entry only for the EXACT same size; otherwise they carve from the tail pointer. The free routine 0x5AE7A marks the entry free and, **when no entry in the table is in use any more, it clears the whole table and resets [0x2082B8]=[0x2082B4] and [0x2082B0]=[0x202598]** (0x5AEB6..0x5AED8). So after every call ends the pool returns to its full size. The same-size conn buffers (0x3F0/0x540) are reused across calls anyway.
- Leak risks: (a) a SCO conn never released (e.g. a link torn down by a path that skips 0x3933E) keeps its entries in use and blocks the reset; same-size reuse still works so repeated identical calls do not grow it; (b) the variable-size 0x66062 buffers (0x1A*n) carve new entries when n changes and are freed at 0x66104; they are covered by the full reset when all freed. The loopback poke repro never calls teardown on error paths; always finish with `0x1802{00}` or power-cycle. Recommendation: after a hardware call test, BTRD 0x2082B0 and check it returns to the configured size (0x1800) once the call has ended. 0x2000 only increases headroom; it is not needed to fix leaks because there is no steady-state leak.

### 10.5 Real (e)SCO link-up uses the same allocator
- The real path Setup_Sync -> negotiate (0x396B4/0x395DA) -> LMP_accepted -> state 4 -> 0x3C56C -> 0x39D9E -> 0x39D00 -> 0x66104 (0x39D42) -> 0x65AF2 (0x39D48) -> 0x398F8 -> 0x5AEE6. 0x65AF2 has eight ROM callers (0x39A54, 0x39B84, 0x39D48, 0x39E88, 0x3B678, 0x3B86E, 0x6E728, 0x6EC62, plus the loopback 0x7D5F6); the legacy-SCO accept path (0x3B672 -> 0x66104, 0x3B678 -> 0x65AF2) goes through the same 0x65AF2 and so the same 0x398F8. Every link-start variant therefore allocates from this pool.
- Sizes do not depend on eSCO vs SCO: 0x398C0(conn,kind) uses only kind (0/1: base 0x140, 2/3: 0xF0) and the multipliers at 0x2039A4 (idle `04 03 03 03`). Differences between the loopback legacy HV3 conn and a real eSCO conn: (i) in the real path 0x66104 runs first and frees stale buffers; (ii) the pair-buffer allocations (0x65ED6/0x65EE4, 2x0x3E8) only when two SCO conns are tracked ([0x203994]/+4 both set), i.e. not for a single HFP link; (iii) the 0x66062 tail allocation depends on [0x203B30]!=0 (idle 7) and 0x5AB94()!=0, which can differ with a real peer; (iv) [0x204460+0x38] is 0 for a real link (0x0A in loopback), which affects only the PCM start and 0x65D76 branch selection (ACL+0x133 bit 1). None changes which allocator is used. The fix therefore applies to a real peer link exactly as to the loopback conn; the only untested item is that the extra 0x66062 allocation (small) also fits in the 0x1800 pool, which it does by a wide margin.


## Addendum 11 - falsification / coverage / correctness review of the pool fix (sonnet-5-5, static)

### 11.1 Q1: every writer of [0x202598] and [0x2082B4]  (verdict: (b), but the path is already running and simply lacks the item)
**[0x202598] (pool payload size)**
- ROM literal refs: only 0x5AC1E (pool init: read, then `str` of the 4-byte-rounded size back at 0x5AC38, guarded by "non-zero") and 0x5AED8 (the free routine's "all free -> reset" path reads it). Neither creates a value from nothing.
- **ROM .data initial image**: the RAM word is copied at boot from ROM 0x8DB0C, which is 0. So the default is 0.
- **Config-record engine (the real "intended" writer).** ROM 0x87249.. holds a table of 7-byte records {id u8, 0, flag u8, addr u32}, 0x24 entries, registered as config block "type 3" (list node at RAM 0x202588 -> registered by 0x15A78 via 0x50D4 into the node list at 0x200674; node = {next, type=3, count=0x24, table ptr 0x87248}). **Record id 0x0A -> RAM 0x202598** (id 0 -> 0x202350 BD_ADDR, id 3 -> function 0x15A7F (name string), id 0x0B -> 0x203881, id 0x0D -> 0x20259E, id 0x0E -> 0x202594, id 0x0F -> 0x2025A4, id 0x10.. -> 0x2026xx, ...). The consumer is the boot-time config processor `0x528E` (called from the boot sequence at 0x832FA, guarded by `[0x200400+0x180] bit2` clear and `0x4CFC()` = config-source vtable [0x20062C] non-zero; at idle [0x20062C]=0x4C63 so it DOES run). It reads item streams (id u8, type u8, LEB128 length, data) through reader 0x4C62 from the two RAM images the host downloaded with the firmware: **"BRCMcfgS" at 0x21E000 (system) and "BRCMcfgD" at 0x21F000 (data, len 0xBD2)**, dispatching each item to the owner of its type via the 0x4E36/0x4D44 sink.
- The shipped BRCMcfgD contains 41 items. Items of type 3 present: ids 3 (name "SDIO 37_4M wlbga_BU RPI"), 4, 5, 15, 22, 34 ... **there is no (id 0x0A, type 3) item**, and no raw write record covers 0x202598 or 0x2082B4 (checked: no occurrence of the address bytes in either image; the "type 3 id 1" and "type 51 id 1" records write other addresses: 0x2038D0, 0x209BAC, 0x209CC4, 0x209D1C, patch RAM 0x0D05EC...). BRCMcfgS only carries 3 items (a pointer 0x9218, the 6-byte BD_ADDR item and the pointer to the data image).
- Indirect/other writers searched: no pc-literal base (0x202580..0x2025A4) plus immediate offset reaches 0x202598; the vendor RAM patch (0xD0200-0xD0C44 and the whole 32 KB dump) contains no literal in 0x202570-0x2025B8 or 0x2082xx; the only generic host-driven write is the standard Write_RAM style vendor command (what our BTWR does). I found no vendor HCI handler dedicated to this parameter.
**[0x2082B4] (pool block pointer)**: writers are (1) pool init 0x5AC42 (`str r0,[r4,#4]` after 0x17856); (2) module (re)init 0x5AD90 -> 0x5ADA4 zeroes [0x2082B0..+0x18] (guarded by the hook slot [0x203528+0xC] being 0); 0x5AD90 is called from the boot stage 0x15944 only (via 0x15A18, guard: `0x5AF34()` = [0x203528] byte, idle 1). Nothing else.
**VERDICT: (b)**. A real writer exists: config item (id 0x0A, type 3) in the firmware's own BRCMcfgD image, applied at boot. This blob simply does not carry it, so the ROM default 0 stays: the missing pool is a configuration omission in the vendor firmware image, not dead code. The config path sets many other type-3 parameters, but those already ran with the blob as shipped; our stub skips nothing else from that path (it replaces exactly one missing item). Better root fix if the host controls the firmware download: append an item `0a 03 04 <size le32>` (LEB128 len 4) to BRCMcfgD and fix its 0xBD2 length (and update whatever checksum/length the loader needs) so the normal boot path creates the pool; not possible post-boot. Confidence 85%.

### 11.2 Q2: eSCO shares the same allocator and pool (confidence 90%)
- `0x65AF2` is the single link-start for every SCO/eSCO flavour (8 ROM callers: 0x39A54, 0x39B84, 0x39D48 (eSCO accept path 0x3C56C->0x39D9E->0x39D00), 0x39E88, 0x3B678 (legacy SCO accept), 0x3B86E, 0x6E728/0x6EC62 (Setup/Enhanced_Setup handlers) plus loopback 0x7D5F6). All reach 0x398F8 -> 0x5AEE6 -> pool [0x2082B4]. There is no separate eSCO allocator.
- Sizes are NOT eSCO/SCO dependent. 0x398C0(conn,kind) = ((base+3)&~3 + 0x10) * mult[0x2039A4+kind]; 0x398F8 uses kind 1 -> 0x150*3 = 0x3F0 (tx) and kind 0 -> 0x150*4 = 0x540 (rx): 0x930 per conn (your "0x498 each" is the same total split differently: 0x3F0+0x540 = 0x930). EV3/CVSD eSCO, HV3 SCO and mSBC-transparent all request exactly these two blocks. The packet-length factor r7 (1 or 2) in 0x65AF2 only scales sizes passed to the scheduler programming 0x663EE/0x664C2, not pool requests.
- Extra pool users in 0x65AF2: pair buffers 2 x 0x3E8 (0x65ED6/0x65EE4) only when two SCO conns are tracked ([0x203994]/+4), and 0x6608C (0x1A*n, small). Single HFP link: ~2.4 KB + small. 0x1800 covers it with margin.
- **The one thing that could break eSCO is the WBS/transparent codec engine, which is OFF here.** `0x65C2E..0x65C3C`: if conn+0xC3 == 3 (air coding transparent, i.e. mSBC/WBS) AND `0x5AB94()` (= [0x208170+0x68], idle 0) != 0, 0x65AF2 calls 0x5A42A and 0x59F6C. 0x59F6C allocates from the same pool via the NON-asserting 0x5ADEA: 0xD0*n, 0xA8*n, **0xD34*n and 0x1AFC*n (~10 KB per channel, from 0x7ADD2/0x7AF74)** plus per-channel 0x300-byte kind-2/3 blocks and 0xC*n tables. If that flag were set (it is 0 and nothing in the loaded config sets it) a 0x1800 pool would be far too small; those allocations fail silently (return 0, no assert) and the module returns an error, giving a possible connect-but-silent. With the flag clear (as shipped) transparent/mSBC data is simply passed to the host over HCI SCO (host codec, as btstack does), and none of this runs. Check by BTRD 0x208170+0x68 = 0 before the real test.
- Other eSCO-vs-loopback differences already listed in Addendum 10 (real [0x38]=0, ACL+0x133 branch, real peer 0x66104 first) do not change the allocator.

### 11.3 Q3: what 0x5AC1C does, the real caller, the size
(a) **0x5AC1C does nothing but build the pool.** Full effect: read [0x202598]; if 0 return; if [0x2082B4]!=0 return; round size to 4, store back; `0x17856(size+0x1B0)` (permanent arena carve); memclr via 0x8216A over size+0x190; set [0x2082B4]=[0x2082B8]=block, [0x2082B0]=size, [0x203530]=block+size+0x20 (table of 50 x 8 bytes). It seeds no routing/codec/PCM defaults and registers nothing. Running it lazily skips no prerequisite.
(b) **Normal caller**: boot task `0x5AC64` (voice/SCO task): calls 0x53C8E, sets list/callback at 0x2082CC (+4 = 0x54F29), 0x8A96, 0x55D88, then **`0x5AC7E: bl 0x5AC1C`**, then enters its event loop on the event group at 0x20828C. Before it, the module init 0x5AD90 (boot stage 0x15944) has already cleared the pool struct and (via 0x59F30) cleared the 0x6C-byte module struct at 0x208170. **There is no ROM constant for the pool size**: it comes only from the config item (type 3, id 0x0A); a correctly configured unit gets it from BRCMcfgD, which this firmware image lacks. The intended value is unknowable from ROM; derive it from demand (per conn 0x930 + 0x3E8*2 pair case + small), which is why 0x1800 is a reasoned, not original, number. For the WBS engine variant (flag set) the real value would be >= ~12 KB per channel.
(c) **Nothing else needs replicating.** The caller does no other work after 0x5AC1C, and the pool is consumed only at allocation time. One real risk to guard: if the module init 0x5AD90 ever re-ran (it is boot-stage only, no HCI_Reset/connect path reaches it in my trace of callers: 0x15A18 only), [0x2082B4] would be zeroed with [0x202598] still non-zero and the stub would carve a NEW 0x19B0 block each time (permanent arena leak, ~33 KB free so ~5 repeats). If a controller-reset path is ever found, make the stub remember the block pointer (a fixed cell in patch RAM) and restore [0x2082B0..B8]/[0x203530] instead of calling 0x5AC1C again. Confidence 80% that no re-init path exists.

### 11.4 Things that could make the real eSCO test crash or be silent
1. [0x208170+0x68] != 0 together with a transparent (c3==3) link: pool far too small, silent allocation failures (see 11.2). Verify it is 0.
2. Pair-buffer case (second concurrent SCO conn): 2x0x3E8 extra; fine for 0x1800 only with one extra conn at most.
3. Arena exhaustion by other runtime allocators before the first SCO call: 0x17856 returns 0 (logs only), pool stays 0, original assert resumes (immediate reset). Mitigation: read [0x200564] vs [0x200568] at startup; ~33 KB free at idle.
4. Patch-RAM relocation (Addendum 10): confirm the stub bytes survive any later HCD download.
5. The first call must come from an SCO request, which it always does; but if the host also enables the WBS flag later, repeat the sizing analysis.
