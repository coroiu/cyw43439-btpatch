# Finding 005 — chip-level reset: backplane/PMU/watchdog map + experiment plan

Our analysis + public register offsets (Broadcom sbchipc.h via Fuchsia bcmdhd mirror) and cyw43-driver
source citations. NOT firmware bytes. Drives the pivot after we proved (findings/004 + log) that the
~43ms SCO reset is an EXTERNAL/hardware reset of the BT core (bypasses all ARM vectors + 0x5ED6; wipes
all RAM + patch-unit + peripherals), which the host can observe and maybe prevent over the backplane.

## Host access primitives (reach ANY backplane address, ~us/sample)
- `cyw43_ll_read_backplane_reg(cyw43_ll_t*, uint32_t addr)`  — cyw43_ll.h:316, impl cyw43_ll.c:2428
- `cyw43_ll_write_backplane_reg(cyw43_ll_t*, uint32_t addr, uint32_t val)` — cyw43_ll.h:315, c:2423
- block: cyw43_ll_read/write_backplane_mem — h:317-318, c:2433/2452 (our BTRD/BTWR use these on the
  0x19000000 BT-RAM window). For registers use the _reg variants (set the SB-access flag).
- single SDIO transaction underneath (cyw43_read_backplane c:357) => fast enough to sample many times
  inside 43ms from an on-device loop (USB-CDC per-command latency is too slow; must poll on-device).

## Backplane register map (absolute addresses)
ChipCommon base 0x18000000; core wrapper = core_base + 0x100000 (WRAPPER_REGISTER_OFFSET).
cyw43_ll.c:134-140 base addrs; :156-162 AI regs/bits; :1224-1271 core up/down/reset; :340-383 window.

Watchdogs (write 0 to disable; offsets from ChipCommon):
- CC watchdog     0x18000080  (ALP/backplane ticks; wdmask decides chip vs core)
- PMU watchdog    0x18000634  (ILP 32.768kHz ticks)
- BT-core-local watchdog: UNDOCUMENTED; likely in the BT core's own block (0x19000000 window or BT
  wrapper). 43ms~=2^20/24MHz (clean power-of-two at a 24MHz ALP) best fits a BT-core-internal WDT.

PMU resource/clock-request block (ChipCommon-relative; may migrate to a PMU core w/ AOBPresent):
- pmucontrol 0x18000600, pmustatus 0x18000608, pmutimer 0x18000614
- min_res_mask 0x18000618, max_res_mask 0x1800061c, res_dep_mask 0x18000624, res_updn_timer 0x18000628
- res_req_timer: struct says 0x18000644 BUT macro PMUREG_RESREQ_TIMER=0x688; res_req_mask 0x648 vs
  0x68c. AMBIGUOUS/paged on 43xx — read BOTH candidates on-chip and compare.

AI wrapper reset-control (per core): IOCTRL = wrapper+0x408 (SICF_CLOCK_EN 0x1, FGC 0x2, CPUHALT 0x20);
RESETCTRL = wrapper+0x800 (AIRC_RESET 0x1). Core "up" = IOCTRL has CLOCK_EN && RESETCTRL==0
(device_core_is_up c:1260). Known wrappers: ChipCommon 0x18100000, WLAN-ARM 0x18103000, SOCRAM
0x18104000. **BT-core wrapper base is UNDOCUMENTED in cyw43-driver (get_core_address c:1224 only knows
WLAN_ARM=1, SOCRAM=2).** Find via the backplane EROM walk: eromptr in ChipCommon (~0x18000000+0xfc),
walk component descriptors (cf brcmfmac aiutils.c) to locate the BT core + its wrapper.

BT<->host SW mailbox (ChipCommon region; cybt_shared_bus_driver.c:47,70-72,96-101):
- BT_CTRL_REG  0x18000c7c  (FW_RDY bit24, BT_AWAKE bit8) <- cheap host-side BT liveness probe
- HOST_CTRL    0x18000d6c  (WAKE_BT bit17, SW_RDY bit24, DATA_VALID bit1)
- WLAN_RAM_BASE 0x18000d68
- cybt_debug_dump()/cybt_ready()/cybt_awake() already read BT_CTRL; a CYBT_CORRUPTION_TEST path exists
  (RPi added corruption tracking) — reuse cybt_debug_dump() as a post-event forensic probe.

## Mechanism hypothesis (to confirm empirically)
SCO setup makes the BT core request an audio/PCM clock or PMU resource that is never granted on RM2
(no PCM/I2S pins; resource not provisioned in NVRAM), so a resource-request/watchdog timer fires at
~43ms and resets/power-gates the BT core. mSBC/WBS specifically programs the I2S/PCM interface via VSC
0xFC6D, so it may bring up an I2S clock domain regardless of 0xFC1C routing=Transport. Public: #1461
(routing=Transport still no SYNC_CONN_COMPLETE), mringwal "crashes or drops", BCM43438 "reset->cmd->
reset ordering maybe needed". VSCs: 0xFC1C Write_SCO_PCM_Int_Param (routing 0=PCM 1=Transport 2=Codec
3=I2S), 0xFC1E Write_PCM_Data_Format, 0xFC6D bt_sco_i2spcm_param (I2S/PCM, WBS).

## Experiment plan (host-side; all writes reversible by power cycle / RESET cmd)
1. Firmware: add BPRD <hexaddr> / BPWR <hexaddr> <hexval> (cyw43_ll_read/write_backplane_reg) + an
   on-device BPFAST that tight-polls a register SET timestamped across an SCO trigger (like FAST but on
   0x18xxxxxx regs). Reuse how BTRD/BTWR get the cyw43_ll handle; use the _reg variants.
2. Baseline (idle + after SLC): BPRD 0x18000080, 0x18000634, 0x18000600, 0x18000608, 0x18000618,
   0x1800061c, 0x18000c7c, 0x18000d6c.  (+ eromptr @0x180000fc for the later BT-wrapper walk.)
3. BPFAST timeline across SCOGO of {CC wdog 0x80, PMU wdog 0x634, min_res 0x618, max_res 0x61c,
   BT_CTRL 0xc7c}: which moves at ~43ms? watchdog counting down? res-mask change? BT_AWAKE/FW_RDY drop?
4. CVSD-vs-mSBC discriminator: a clean CVSD SCO (no WBS/0xFC6D) vs mSBC, each with BT_CTRL liveness
   before/after. CVSD survives + mSBC resets => audio-clock-resource confirmed.
5. Mitigation probes: disable CC+PMU wdog (BPWR 0x18000080 0 / 0x18000634 0); or pin suspect resource
   in min_res_mask; then SCOGO. If disabling a wdog turns the 43ms reset into a HANG => found the
   resetter. Then narrow to the exact register/bit = the host-side fix (ship as data).

## Key source citations
- $PICO_SDK_PATH/lib/cyw43-driver/src/cyw43_ll.c (:134-140,156-162,1224-1271,
  340-383,2423-2458), cyw43_ll.h (:315-318)
- $PICO_SDK_PATH/src/rp2_common/pico_cyw43_driver/cybt_shared_bus/
  cybt_shared_bus_driver.c (:16-17,47-72,96-101)
- sbchipc.h (chipcregs_t) offsets via fuchsia bcmdhd include/sbchipc.h
- pico-sdk#1461; btstack-dev BCM43438 thread; Linux hci_bcm/btbcm SCO-routing patches

## 6. EROM decode (live, eromptr @0x180000FC = 0x18108000) — BT-core wrapper = 0x18106000
Broadcom AI EROM. CI entry: mfg=bits[31:20] (Broadcom=0x4bf, ARM=0x43b), cid=bits[19:8]. ADDR desc low
byte: 0x05=slave, 0x35=sized slave (size in next word), 0x85/0xc5=wrapper. Terminator 0x0000000F.
Decoded cores (cid | mfg | slave | wrapper):
- 0x800 Bcom  ChipCommon     slave 0x18000000  wrapper 0x18100000
- 0x812 Bcom  (PMU/bridge?)  slave 0x18001000  wrapper 0x18101000
- 0x829 Bcom  SDIO dev       slave 0x18002000  wrapper 0x18102000
- 0x82a Bcom  WLAN ARM-CM3   slave 0x18003000  wrapper 0x18103000   (matches cyw43 WLAN_ARMCM3)
- 0x80e Bcom  SOCSRAM        slave 0x18004000 (+RAM 0x0/0x10000000/0x1e000000) wrapper 0x18104000
- 0x135 ARM   (ARM core)     (+0x18000000 rgn)  wrapper 0x18105000
- 0x240 ARM   **BT CORE**    slave 0x19000000 (16MB)  wrapper **0x18106000**  <= BT-RAM window we use
- 0x367 ARM   (axi?)         slave 0x18107000
- 0x366 ARM   OOBR/EROM      slave 0x18108000
- 0x301 ARM   (apb bridge?)  slave 0x18200000 (1MB)  wrapper 0x18109000
- 0xfff ARM   default/leftover regions (0x80000,0x10080000,0x18005000,0x1810a000,0x1c000000,0x1e0a0000)
=> BT-core AI wrapper 0x18106000: IOCTRL 0x18106408 (CLOCK_EN b0, FGC b1, CPUHALT b5), RESETCTRL
0x18106800 (AIRC_RESET b0). Poll these to see the hard reset directly.
NOTE: fast alternating backplane reads are stale-prone; use TRIPLE-read + ~30us gaps, keep last.
