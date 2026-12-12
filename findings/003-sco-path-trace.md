# Finding 003 - SCO Setup path trace (static, ROM-only)

Source: static disassembly of the BT-core ROM dump (base 0, Thumb-2), Python capstone.
All addresses are BT-core ROM addresses. Nothing here was run on hardware. Confidence tags:
HIGH = read directly in code, MED = inferred from structure, LOW = guess.
This file is our own analysis; no firmware bytes are reproduced beyond 2-byte patch sites.

## 0. Corrections / refinements to finding 002

- OGF1 table entries are {handler|1, paramlen}. Setup_Sync (0x28) -> handler 0x6e024, NOT 0x14342.
  0x6e024 validates the command (0x6d4de), emits Command_Status (0x41244) and, if status==0,
  DEFERS the real work: `0x293fe(conn, msg, cb=0x14343)`. So 0x14342 is the deferred worker
  (runs later from the task/queue, same `cmp #0x428` Setup-vs-Accept split). Accept (0x29) ->
  0x6e054, Reject (0x2A) -> 0x6e0b4, Enh_Setup (0x3D) -> 0x6e894, Enh_Accept (0x3E) -> 0x6ed36.
  The immediate Command_Status is why the host sees the command "accepted" and then silence.
- Vendor OGF 0x3F goes 0x6d260 -> 0x11a96 -> table at 0x86320 (8 bytes per OCF).
- `0x14342` first calls 0xf4a6(handle, 3) to find the ACL conn (HIGH) and 0xff8c([acl]) to classify
  (1 = no SCO link yet; 0/2 = existing SCO/eSCO link being modified; 2 = existing eSCO).

## 1. Setup path: what gates SYNCHRONOUS_CONNECTION_COMPLETE (Q1)

### 1.1 Control flow (new link, classification == 1)
1. 0x14342 -> 0x396b4 (parameter negotiation, allocates the SCO conn slot via 0x395da).
   - Bad/unsupported params (e.g. airtime fields, packet-type mask empty): returns a nonzero HCI
     status -> 0x14342 calls 0x41bbe IMMEDIATELY with that status. This is the ONLY path that emits
     the completion synchronously. (HIGH)
   - Success (returns 0): marks conn (+0xD0 |= 0x2000 "setup in progress", +0xE4 |= 0x80), then
     0x3dd90 -> 0x3db1e with event 0.
2. 0x3db1e is a per-SCO-conn EVENT-DRIVEN STATE MACHINE. State = conn+0xE4 bits[12:8]; a previous
   state is kept in bits[17:13]; the handler's return value is the new state (0x10 = finished/free).
   Jump table at 0x3db9e (tbb, 16 states, base = table address, not +4). Decoded rows (HIGH):
   - S0: ev0 -> 0x3da46 (start); ev8 -> 0x3d9a8
   - S1: ev1 -> 0x3c7ca or 0x3d9a8; ev2 -> 0x3d97e
   - S2: ev3 -> 0x3d896; ev4 -> 0x3d872
   - S3: ev5 -> 0x3c440 (FAIL completion); ev8 -> 0x3d768; ev0xb -> 0x3d694 (reject/fallback)
   - S4: ev0xa -> 0x3c56c (SUCCESS completion); ev0xb -> 0x3d694; ev8 -> 0x3d768
   - S6/S12: ev0xd -> 0x3c800 (send the LMP request)
   - S7: ev5/6/8 -> 0x3d666 / 0x3d4e6 / 0x3d49c
   - S8: ev0xa -> 0x3c440;  S9: ev0xc -> 0x3c440
   - S13: ev0xe -> 0x3c56c (SUCCESS, legacy-SCO path);  S14: ev0xf -> 0x3c4dc;  S15: ev0xa/0xb/8
3. S0/ev0 -> 0x3da46 does local admission: 0x3ca84 (slot/bandwidth schedulability check, MED).
   - Returns 0 (cannot schedule): sets host status **0x0D** into acl+0xA2 and goes straight to
     0x3d694 -> completion. IMPORTANT: so the early "status 0x0D reject" seen on hardware can be a
     LOCAL resource rejection by this check, not necessarily the peer rejecting. (MED-HIGH)
   - Nonzero: saves prev-state, posts a deferred callback (0x64d64, type 2, cb 0x3c8ac) that
     re-enters the machine as ev 0xd, returns state 6.
4. S6/ev0xd -> 0x3c800 -> 0x3c7ca: sends the LMP request. eSCO: 0x3c61a builds LMP_eSCO_link_req
   (0xFE escape + ext opcode 0x0C) and queues it with 0x369fe, returns state 4. Legacy SCO: 0x3c71a
   sends LMP_SCO_link_req (LMP opcode 0x2B) via 0x26c88, returns state 0xD. (HIGH)
5. THE WAIT: in S4 (eSCO) / S13 (SCO) the machine does nothing until the PEER's LMP answer arrives:
   - LMP_accepted(_ext) rx handler 0x27126 -> 0x3df50 -> ev 0xa  => 0x3c56c => 0x41bbe(status 0)
   - LMP_not_accepted rx handlers 0x272ae / 0x2743e -> 0x3dfd8 -> ev 0xb => 0x3d694 => 0x41bbe(err)
     (0x3d694 first tries a FALLBACK: if more packet-type bits remain, it fabricates a new
     Setup_Sync (opcode 0x0428, bandwidth 0x1F40) and re-queues it via 0x293fe cb 0x14343,
     i.e. the controller silently retries with a lower packet type before reporting failure.)
   - ACL detach (0x629ea, ACL state 0xC) -> ev 5 => 0x3c440 (fail completion).
   Nothing else posts events into S4/S13.

### 1.2 Answer to Q1
SYNCHRONOUS_CONNECTION_COMPLETE (0x41bbe, r3==0 -> event 0x2C) is emitted only from:
  (a) 0x14342 on a synchronous negotiation error,
  (b) 0x3d694 on local-admission fail (0x0D) / peer LMP_not_accepted,
  (c) 0x3c56c after the peer's LMP_accepted (success, status 0),
  (d) 0x3c440 after ACL detach / link failure,
  (e) 0x14510 (Enhanced Setup twin), and 0x7d5dc (tail, unexamined).
The state flag it waits on is "peer LMP answer arrives" (state S4 / S13). **I found NO SCO-specific
response timer anywhere in 0x3da46, 0x3c800, 0x3c7ca, 0x3c61a, 0x3c71a, 0x26c88, 0x369fe. If the peer
never answers, the machine sits in S4/S13 until the ACL link itself dies** (supervision timeout
-> ev 5). This matches "completion never arrives, chip stays alive" (HCI/ACL keep working). I could
NOT prove a generic LMP response timeout does not exist elsewhere (not located; 30 s would be the
spec value) so a long-enough wait might eventually fail. (MED-HIGH)
Debug aid for hardware: read state = (u32 at conn+0xE4 >> 8) & 0x1F. SCO conn pointer = [acl+0x20].
S4 or S13 after the hang confirms hang A (waiting for peer); S6 would mean the deferred ev 0xd
never ran (task starvation).

## 2. PCM / peripheral access in the SCO path (Q2)

The PCM/audio-interface register block is at **0x351000** (plus 0x350034 enable, 0x352108 pad/clock,
0x3200b8 clock-select via 0x7758). Writers: 0x5e26a (PCM program+enable, reads the 0xFC1C/0xFC1E
parameter bytes at 0x20266C), 0x5e3cc (disable), 0x5e418, 0x5e584 (alt interface), 0x5e9c6 / 0x5ea24
/ 0x5ea62 (per-channel enable/disable; mode byte [0x203895]: 0=PCM, 1=alt, 2=other).
Callers found: 0x5e9c6 <- 0x65660 (inside the SCO data-service routine 0x65602, only when the
SCO channel already carries data); 0x5ea62 <- 0x12170 (a vendor command handler that toggles bit 6
of [0x204473]).

RESULT: **the PCM block is NOT touched anywhere in the setup/negotiation/LMP/completion path**
(call-graph walked from 0x14342, 0x396b4, 0x3da46, 0x3c800, 0x3c56c, 0x3c440, 0x3d694 to depth 7:
only baseband 0x318dxx, trace 0x3524xx, WDT 0x329000 literals appear). So the "SCO setup
spin-waits on a PCM status bit" hypothesis is NOT supported for the pre-accept path. (HIGH for the
reachable direct-call graph; indirect/table-dispatched callees not covered.)

Genuine peripheral SPIN-WAITS found (candidates, no code in the pre-accept path):
- **0x318D00 baseband doorbell** busy-poll loops (write cmd, then `while (reg & busy)`):
  entries 0x671c2/0x671da/0x671f4/0x6720e/0x67228(?)/0x67240/0x67258; the poll branches are at
  0x671d6, 0x671f0, 0x6720a, 0x67224 (busy bit 0x10), 0x6723c, 0x67254 (busy bit 0x20),
  0x67274 (mask 0x30). Each loop has NO timeout. They are the per-SCO-channel baseband command
  routines (start/stop channel N, channel id in cmd bits 11+ / 19+), reached through the
  packet-type dispatch tables around 0x8ac6c..0x8ac94 (callers 0x3a66a, 0x3a6c6, 0x3abd6, 0x3aea6,
  0x3b45c via 0x3b776/0x3b5d2/0x39d00-family) i.e. AFTER the peer accepted (success path 0x3c56c ->
  0x39d9e/0x3b776). Direct reachability from 0x3c56c was NOT proven (table dispatch). (MED-LOW)
- **0x352424 bit 0x80000** in the trace-FIFO writers 0xa918 / 0xa956 (and 0xaa98 family): spin
  until the previous trace word is acked. Guarded by debug flags ([0x2022B0] bit 2, [0x2022B0]
  &0x20000), so not normally active. Low relevance.
Caveat on hang B (post-accept 0x318D00 wedge): that would stall the BT core itself and HCI would
stop answering, which contradicts "chip stays alive". It needs the peer to have accepted, which the
logs say did not happen. Treat as unlikely for #1461 as currently observed.

## 3. Write_SCO_PCM_Int_Param (0xFC1C) and routing (Q3)

- Handler: table 0x86320[0x1C] -> **0x120c0** (param len 5). It forwards the 5 HCI params to 0x399be.
- 0x399be stores them into a packed config block at **0x20266C**:
  - param1 SCO_Routing -> byte [0x20266E] bits[5:3]  (0=PCM, 1=HCI, others reserved)
  - param2 PCM interface rate -> [0x20266C] bits[5:3]; param3 -> bit 2; param4 -> bit 1;
    param5 -> [0x20266E] bit 2. Bits[7:6] of [0x20266E] are a SEPARATE runtime "SCO data mode"
    set by 0x5ab1e (not by 0xFC1C).
  - If routing changed and [0x202670]==0 it walks the 3 ACL conns and re-runs the SCO (re)config
    (0x3c348 / 0x66104 / 0x65af2).
- READ in the SCO path: 0x65bb2 (inside 0x65af2, the SCO link baseband setup, called from 0x39d9e
  on the success path and from the accept paths 0x6e728/0x6ec62) COPIES the routing into the
  per-conn field **conn+0xE4 bits[26:24]**. That per-conn value is then tested (==1 means HCI) at:
  0x39b96, 0x41c70 (completion-event builder, together with cfg [0x202518]&0x20000), 0x41cfc,
  0x598d0, 0x599b8, 0x59d8a, 0x65a5a, 0x65cb0/0x65cbe (passed to 0x38da6), 0x6613c;
  and the global byte is read directly at 0x66d8e (SCO data service) and in the 0x59xxx/0x65xxx/
  0x66xxx data/scheduling code. 0x5ab94 returns the "SCO-over-HCI active" flag [0x208170+0x68].
  Effect (MED): routing==1 selects HCI buffering/scheduling in the data path; the PCM block
  (0x351000) is touched by the PCM enable functions regardless of how the setup-path hang is
  resolved.
- VERDICT: **0xFC1C SCO_Routing=1 does NOT bypass anything on the Setup/LMP/completion path.** The
  hang point (waiting for the peer, section 1) is upstream of every routing test, and the PCM
  block is never touched in that path, so there is no PCM spin to bypass. Routing=1 is still
  likely REQUIRED for audio-over-HCI to flow after a link is established (routing 0 feeds the
  link from the PCM FIFO). It predicts: "0xFC1C fixes audio data path, not the completion hang".
  Note routing is also copied into the connection only at link-up time, so send 0xFC1C BEFORE
  Setup_Sync.

## 4. Route A patch candidates (Q4)

Patchram patches whole aligned dwords (finding 001); "halfword at X" means the dword containing X.

| # | Target | Current | Patched behavior | Purpose / risk |
|---|--------|---------|------------------|----------------|
| P1 | Timeout for peer-silent setup. Hook at 0x3c7fa (state-return in 0x3c7ca, returns 4 after the LMP eSCO req) and 0x3c850/0x3c85a (SCO cases) | returns the wait state | redirect to a RAM stub that arms a one-shot timer (N s) whose callback does: `acl+0xA2 = 0x22 (LMP resp timeout)` then `0x3db1e(conn, 0xB)` (or `0x3dfd8(acl, 0x22)`), which drives the existing failure path 0x3d694 -> 0x41bbe | THE real #1461 fix. Needs a ROM timer/one-shot API that I did NOT identify (0x64d64 is a deferred-callback poster, not a timer). Needs further RE of the timer facility. Also must cancel the timer on ev 0xa/0xb. |
| P2 | Host-side equivalent (no ROM patch) | n/a | host starts a timer on Setup_Sync; on expiry issues HCI Disconnect(SCO handle) if it exists, else Disconnect(ACL) or Create_Connection_Cancel semantics; resets state | Safest first step; recommended before P1. Need to verify a timed-out half-open SCO can be cleaned by Disconnect (state S4 has no handle yet; handle exists in conn+0xD2 only after 0x395da). |
| P3 | Defeat 0x318D00 busy-poll loops (only if hang B is ever shown) | `bne` back-branch (2 bytes, 0xD1FB) at 0x671d6, 0x671f0, 0x6720a, 0x67224, 0x6723c, 0x67254, 0x67274 | halfword -> Thumb NOP 0xBF00 | Removes the unbounded spin; command may not have completed. DIAGNOSTIC only, one site at a time. |
| P4 | Force local admission (0x3ca84) to pass | 0x3da7e `cbz r0` after 0x3ca84 | patch halfword at 0x3da7e to NOP so the "cannot schedule -> 0x0D" branch is never taken | Only to test whether early 0x0D rejects were LOCAL. Likely produces a broken link if scheduling really failed. Diagnostic. |
| P5 | Force HCI routing default (alternative to 0xFC1C) | cfg byte [0x20266E] bits[5:3] RAM-initialised at boot (init site not located) | set to 1 | Not needed; the host can send 0xFC1C. Listed for completeness. |

## 5. Open items / assumptions to re-check
- Whether a generic LMP response timeout exists elsewhere (would turn the hang into an eventual
  failure). Test on hardware by waiting > 30 s after a silent Setup_Sync and reading the state field.
- The 0xFC1C-vs-completion verdict relies on static reading; confirm by sending 0xFC1C(1,...) before
  a Setup_Sync to a silent peer (expect: still no completion).
- Table-dispatched callees (0x8ac6c.. tables, task-queue callbacks) were not walked; absence of a
  PCM access in the setup path is HIGH only for direct calls.
- Tail code 0x7d5dc also calls 0x41bbe (not examined).

## 6. Addendum (follow-up): conn arrays, rx guards, generic LMP response timeout

### 6.1 Where the structs live (HIGH from code, idle dump consistent)
- SCO/eSCO conn structs (the 0x150-stride ones with +0xD0/+0xD2/+0xE4): a STATIC array of 3 at
  **0x2066CC + k*0x150, k=0..2** (0x2066CC, 0x20681C, 0x20696C). No ACL lookup is needed to read
  them. In use = +0xD0 bit 0x1000; negotiating = bit 0x2000; eSCO = bit 0x4000; +0xD2 = SCO handle
  (u16); +0xE4 = state word (state = (u32>>8)&0x1F, prev state = bits[17:13], routing bits[26:24]);
  +0xD7 = owning ACL index (1-based).
- ACL conn structs: count byte at **[0x202330]** (0xB in the idle dump), pointer to an array of
  pointers at **[0x202344]** (0x20FFA4 in the idle dump; all entries 0 when idle, filled at connect).
  acl(n) = [[0x202344] + 4*(n-1)], n = 1..count (that is 0xee4a). On ACL: +0x1C bit 0x100000 = valid,
  +0x64 = ACL handle (u16), +0x20 = pointer to its SCO conn, +0xA1/+0xA2 = last status, +0x26 bit6 = TID/role.

### 6.2 LMP rx guards (accepted / not_accepted)
- PDU layout used by the rx code (pdu = [0x2058B8+4]): +0xC = LMP byte0 (opcode<<1 | TID), +0xD =
  byte1, +0xF = byte3 (for *_ext: the replied ext opcode), +0x10 = byte4 (error code).
- LMP_accepted_ext with reply ext opcode 0x0C (eSCO_link_req): 0x2731e case 0xC -> 0x3df50 -> posts
  ev 0xA to [acl+0x20]. Plain LMP_accepted of opcode 0x2B (SCO_link_req): 0x27074 -> 0x3df50.
  Remove variants (0x0D / 0x2C) -> 0x3dfd2 (also ev 0xA).  0x3df50 has NO TID check, NO state check,
  NO conn match beyond [acl+0x20]; a null SCO ptr is ignored by 0x3db1e. The only filter is the state
  table: ev 0xA is acted on only in S4 (->0x3c56c), S8, S15; in any other state it is ignored.
  => the controller does not drop a valid accept by TID. It can ignore it only if the SCO conn is not
  in S4 (or [acl+0x20] is wrong) at that moment, or if an upstream layer (baseband ACK/seq filter,
  rx routing to the right ACL) drops the PDU before 0x27074 - NOT examined.
- LMP_not_accepted_ext (reply ext 0x0C): 0x273b6 -> 0x3dfd8(acl, [pdu+0x10]). 0x3dfd8 DOES guard:
  returns silently if [acl+0x20]==0 or if pdu TID bit ([pdu+0xC]&1) != acl+0x26 bit6. So a reject
  with a mismatched TID is dropped (then you also hang); an accept cannot be dropped that way.

### 6.3 Generic LMP response timeout EXISTS (MED-HIGH)
- Pre-send hook 0x26df6 (called from the LMP tx path at 0x3645a): for an opcode whose entry in the
  LMP opcode tables (normal @0x8A730, ext @0x8A960, 8 B/entry) has byte7 bit0 set it ARMS a response
  timer for that ACL: sets bit n in the pending mask **[0x20592C]** and zeroes counter byte
  [0x20592C+8+n] (0x28e8e). Table check: ext 0x0C eSCO_link_req byte7=0x19 (bit0=1), ext 0x0D
  remove_eSCO 0x39, normal 0x2B SCO_link_req 0x19: all ARMED. accepted/not_accepted/detach: bit0=0.
- If a timer is ALREADY pending for that ACL the hook returns 0 and the new PDU is NOT sent (deferred):
  only one request outstanding per ACL. A stuck eSCO request therefore also blocks later LMP requests
  on the same ACL until the timer fires.
- Periodic service 0x29060 (via 0x2eae6 / 0x295be) increments the counters; when a counter exceeds
  **0x30 ticks** (variant mode uses byte [0x202AD4] when [0x202518]&8 and [0x202520] has the bit) it
  clears the bit and calls **0x62b82(n)**: writes status **0x22 (LMP response timeout)** into
  acl+0xA1/+0xA2 and tears the link down (ACL state 0xA path 0x28de4 / 0x6262c). When the ACL goes to
  state 0xC, 0x629ea posts ev 5 to the SCO conn -> 0x3c440 -> failure completion.
  Tick length not determined; 48 ticks at 0.625 s would equal the spec 30 s (unverified).
- So the "hang" should resolve after roughly 30 s: ACL Disconnection_Complete (reason 0x22) plus a
  failed Sync_Conn_Complete. If hardware waited < 30 s, the earlier "forever" was not forever.
  CHECK: wait > 35 s after a silent Setup_Sync. Pending mask readable at [0x20592C] (bit n = ACL n);
  its counter byte at 0x20592C+8+n.
- Caveats: the legacy-SCO path (0x3c71a) may pass a tx callback and skip extra tracking; state S13
  (legacy) advances on ev 0xE from 0x3e002, whose trigger I did not trace. The hook pointer
  [0x202ACC] is NULL in the idle dump, so the default path is live.

## 7. Addendum 2: hardware shows a core RESET before slot allocation

Hardware facts (coordinator): ~100 ms after Setup_Sync the controller stops answering HCI; by
0.5-0.8 s the patchram enable bitmap is wiped (ROM re-init); no exception dump at 0x204158; SCO
slots and LMP timer mask never populate. Everything below is static; confidence tags as before.

### 7.1 The reset mechanism (HIGH)
- The watchdog is wired to NMI. Vector 2 (NMI) = 0x2b5 -> 0x2ac: `cpsid i; bl 0x5ed6`, and 0x5ed6
  is the "forced reset" routine (writes the WDT block at 0x329000 with a minimal count, enables it,
  spins). So a watchdog bark = NMI = immediate forced reset. No exception dump is written on this
  path (the dumper 0x9268 is only reached from HardFault/MemManage/BusFault/UsageFault), which
  matches "no dump at 0x204158". The 0x249F00 reload in the dumper is therefore NOT the cause.
- The WDT is armed at init by 0x5e36(1): reload 0x9896800, later replaced by the runtime value
  **0x2DC6C00 (48,000,000 counts)** via 0x5e90. The runtime KICKER is a software-timer callback
  at **0x5e94** (timer object 0x203eb0, period **0x7A120 = 500,000 us = 0.5 s**, started by 0x5ec0)
  which re-writes the WDT (0x5e90). There is no kick from the main loop elsewhere (callers of
  wdt_set 0x5e30: 0x50c0/0x50ce [terminal spins], 0x5e58 [init], 0x9364 [dumper], 0x12f14).
- Mechanism: if the CPU is stuck anywhere (non-MMIO loop, deadlock, ISR storm), the 0.5 s timer
  callback never runs, the WDT expires (about 0.5-1 s after the last kick if the counter clock is
  ~48 MHz; clock not verified), NMI -> 0x2ac -> 0x5ed6 -> reset. Observed timing (dead at ~100 ms,
  wiped by 0.5-0.8 s) fits "stuck from ~100 ms, bark within the next 0.5-1 s".
- Other forced-reset callers of 0x5ed6: **0x179ba** (event-buffer allocator 0x1797a, on allocation
  failure after logging fatal code (5,1)) and **0x5af1c** (fatal code 0x13). The command-buffer
  allocator 0x179dc logs (5,2) but does NOT reset. 0x1797a is used by every HCI event builder
  (0x411e4), including Command_Status (0x41244) and Sync_Conn_Complete (0x41bbe).

### 7.2 Pre-allocation path walk (Q1): NO peripheral access, NO spin (HIGH for direct calls)
Walked 0x6d4de, 0x41244, 0x293fe (queue copy via 0x179dc), 0x14342, 0xf4a6, 0xff8c, 0xfe24,
0x396b4, 0x395da, 0x394ae, 0xf7de, 0x3959a, 0xf690 to depth 6:
- Peripheral literals reachable: only the forced-reset routine (via the event allocator failure
  branch) and the debug trace FIFO 0x352400 (via the event sender 0x40e52, debug-gated).
- The 0x318D00 doorbell busy-polls (0x671xx) are NOT on this path. They are only reachable via the
  state-machine success/teardown handlers (0x3c56c/0x3c4dc -> 0x39d9e/0x3b776 -> ... table at 0x8ac6c),
  i.e. after the peer answered. They cannot explain a reset before slot allocation.
- 0x394ae (slot search) and 0x395da (slot fill) contain only bounded loops over the 3 SCO structs; the
  slot is filled immediately after 0x394ae returns, so it is not obviously "pre-alloc" at the CPU
  level: with a 3 ms first sample and a 100 ms wedge, a brief populate could be missed, or the
  deferred worker never ran. TWO things to separate on hardware: (a) did the deferred worker
  (0x14342) ever start? (b) where is it stuck?
- Hook table: 0x394ae, 0xf7de, 0x65af2 and others first call a RAM hook pointer from the table at
  0x208D9C (+0x150, +0x198, +0x138, ...). It is all zero in the idle dump. If the vendor patch blob
  installs a hook at runtime (e.g. +0x150 for slot alloc), that RAM code runs here and is NOT in the
  ROM. Read 0x208D9C..0x208F3C live after boot and after the event.

### 7.3 Candidate wedge sites (software loops, unproven)
No MMIO-spin on the path; the stuck CPU must be in (i) a data-dependent software loop, (ii) an
interrupt storm, or (iii) the event-allocator failure reset (not a stuck CPU, but an immediate
reset). Loops on the pre-send path worth checking: 0x3ca84 (packet-type/slot admission search,
outer loop back-edges 0x3ce2e/0x3ce36 -> 0x3cabe; the early "0x0D" local reject is its normal exit),
0x3d3ea (loop 0x3d49a), 0x3ce38, 0x64a2a / 0x64b9a (scheduler). I did not prove any of them unbounded.
(iii) is plausible if events are not drained: 0x1797a fails -> forced reset; check the error record.

### 7.4 Decisive reads (cheap, no code)
- **Fatal-code record at 0x2048B0 (20+ words, index = code, value |= flags; written by 0x1017e)**.
  It is not cleared by the boot path I traced, and is all zero in the idle dump. After the reset,
  nonzero word 5 (0x2048C4) bit 0 = event-alloc failure reset (0x179b4); bit 1 = command-alloc
  failure; word 0x13 (0x2048FC) = 0x5af16 fatal. This separates (iii) from a stuck-CPU watchdog.
- Event pool state 0x20276C (+1 byte = pool selector) and 0x200574 (pool descriptors, stride 0x24,
  free count at +0x10) right before the event.
- Hook table 0x208D9C (see 7.2).

### 7.5 Patch targets (Q3) - honest status
I did NOT find a verified wedge instruction, so I cannot rank a definitive fix. Ranked options:
1. Instrumentation first: patch the entry of 0x14342, 0x396b4, 0x395da, 0x3da46, 0x3c800, 0x369fe,
   0x3645a with a 4-byte branch to a RAM stub that stores a breadcrumb byte (e.g. at 0x21A000) and
   then executes the displaced instruction(s). The last breadcrumb written before the reset names the
   stuck stage. Safest, reversible.
2. If 7.4 shows an event-alloc failure reset: the call at 0x179ba (`bl 0x5ed6`, two aligned dwords
   0x179b8 and 0x179bc) can be NOPed (0xBF00 x2 over 0x179ba..0x179bd), but 0x41bbe and other event
   builders dereference the returned buffer without a null check, so this converts a reset into a
   fault (dump) - diagnostic only; the real fix would be draining/limiting events.
3. 0x318D00 busy-poll branches (0x671d6 etc., see section 4 P3): NOT supported by this trace.
4. Keep P1/P2 of section 4 (timeout / host-side) as secondary, since a reset precedes any LMP timer.

## 8. Addendum 3: CORRECTION to 7.1, and VSC config answers

### 8.1 Correction (HIGH)
The NMI vector (vec 2 = 0x2b5) does NOT go to 0x2ac/0x5ed6. Entry 0x2b4 is two NOPs then `b 0x306`;
0x306 = `push; bl 0x5ee8; pop; b 0x2c0`. So NMI = 0x5ee8 (NMI/WDT service) and then the shared
fault stub 0x2c0 -> crash dumper 0x9268 (saves frame near 0x2041C0..0x204270, arms WDT 0x249F00) ->
spin at 0x2ea -> second-stage reset. 0x5ed6 (forced reset) is only reached from 0x179ba, 0x5af1c
and the unreferenced block at 0x2ac. A watchdog bark therefore DOES run the dumper; the dump is
probably erased by the post-reset init (0x44c/0x754 scatter/zero), which is why 0x204158 looked empty.
The NMI frame's stacked PC = where the CPU was stuck. VTOR is written once (0x84298 area) to 0, so
vectors stay in ROM (0x0). See findings/004 for the capture stub.

### 8.2 Config VSCs (see also section 3)
- 0xFC1C Write_SCO_PCM_Int_Param, 5 params -> 0x399be: [routing, pcm_rate, frame, sync_mode, clock_mode]
  stored as routing=[0x20266E]b5:3, pcm_rate=[0x20266C]b5:3, frame=[0x20266C]b2, sync=[0x20266C]b1,
  clock=[0x20266E]b2. Idle RAM dump 0x20266C = d2 00 04 00: routing 0 (PCM), rate code 2 (512 kHz),
  short frame, sync MASTER, clock MASTER. (No ROM init of these defaults found; RAM-init data.)
  "Route HCI, do not drive PCM": 01 02 00 00 00.
- 0xFC6D Write_I2SPCM_Interface_Param (vendor OCF 0x6D, handler 0x12688): params [enable, role,
  sample_rate, clock_rate] -> byte3 (0x20266F)=enable, [0x20266C] bit1 = role (shared with PCM sync),
  [0x20266E] b7:6 = sample rate code, [0x20266C] b5:3 = clock rate (shared with PCM rate). Returns 0x12
  if sample_rate==0 and [0x208170+0x69] is set. Disabled/slave: 00 00 00 00 (send BEFORE 0xFC1C, it
  overwrites the shared bits). Byte3 bit0 only picks the I2S-vs-PCM register programming branch in
  0x5e26a; the interface is brought up only when the SCO datapath starts (0x65660 -> 0x5e9c6), not in setup.
- 0xFC1E Write_PCM_Data_Format_Param (handler 0x120f0, 5 params) -> [0x20266C]/[..6D] format bits; not needed.
- 0xFC7E (handler 0x127a2, u8 + u16) -> 0x5ab1e: sets "WBS/mSBC" flag [0x208170+0x68] and
  [0x20266E] b7:6 = 1; tested by 0x5ab94 and the completion builder 0x41c78. Needed for mSBC only.
- Indirect calls on the Setup path: every ROM hook is null-guarded (RAM hook table 0x208D9C offsets
  +0x84,+0x8C,+0x90,+0x98,+0x138,+0x150,+0x198; event-sender hooks; and patch-function 0x23 via 0x5efc6,
  guarded by presence bit 3 of [0x208D60]). No unguarded null indirect call found, but those hooks can
  point into the vendor patch RAM at runtime (table is zero in the idle dump).
