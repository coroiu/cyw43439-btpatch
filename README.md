# cyw43439-btpatch

A small, reusable patch that makes **HFP (SCO/eSCO voice)** work on the Infineon
**CYW43439** Bluetooth controller (Raspberry Pi RM2 module; e.g. the Pimoroni Pico
Plus 2 W). **Target firmware: the BT blob shipped with pico-sdk 2.1.1** (BT-core ChipID `0x1545A9AF`); any other build is
refused with `ERR_SIGNATURE` and left untouched. The vendor firmware crashes on SCO audio setup
([pico-sdk #1461](https://github.com/raspberrypi/pico-sdk/issues/1461)) and Infineon
has no fix. This patches the controller firmware at runtime, over the SDIO backplane,
with no vendor toolchain. License: Apache-2.0.

## Status

Two layers, both in the library:

1. **Crash fix** (`FIX.md`): the SCO buffer pool is never created, so SCO setup panics the controller.
   Fixed; validated on hardware, legacy SCO and eSCO.
2. **Voice over HCI** (`SCO-OVER-HCI.md`): with the crash gone, the vendor firmware still rejects
   host->controller SCO packets (Hardware_Error) and never delivers voice to the host. Six more hooks make
   the controller's own SCO plumbing work, so **a real HFP call carries audio in both directions over
   plain HCI SCO packets** (microphone and playback), with correct flow control, for **CVSD and
   transparent mSBC (wideband)**.

**Proof so far is narrow: one headset (Sony WH-1000XM3), one SCO link, one board.** Verified end to end on a Pimoroni Pico Plus 2 W against that headset. CVSD: mic frames flow without
loss, playback is pop-free by ear and its glitch counters read zero overflows. mSBC: BTstack's decoder
saw 0 bad (PLC) frames over 20 s runs at exactly 133 frames/s with a tone being sent the other way, no
controller reset (5 of 5 runs; 1 PLC frame in the longest set), the on-chip codec engine stays off. Not
supported: legacy SCO (HV3) links - some peers (e.g. a WH-1000XM4) accept only HV3 for CVSD; check `link_type` in
`Synchronous_Connection_Complete` and drop such a link (mSBC works on that headset). Not
verified: mSBC playback by ear, multiple simultaneous SCO links, other headsets, an intermittent
controller reset seen once in 15 early CVSD runs. Details and limits in `SCO-OVER-HCI.md`.

## What the bug is

Not a hardware fault — a firmware panic. The controller's SCO audio-buffer pool is never
created, because its size word is meant to come from a config item that Infineon's config
image omits. When SCO link-setup tries to allocate its audio buffers, the allocator finds
no pool and executes a watchdog-reset assert. The fix installs a tiny redirect (via the
firmware's own patchram unit) that creates the pool lazily on the first SCO allocation.
Full write-up and the exact patch in **`FIX.md`**.

## Use it

pico-sdk / cyw43 project. Vendor it as a submodule:

```cmake
add_subdirectory(path/to/cyw43439-btpatch/src)
target_link_libraries(your_target PRIVATE pico_cyw43_arch_threadsafe_background cyw43439_bt_sco)
```

`cyw43439_bt_sco` is an INTERFACE target: its sources compile inside *your* target, so `cyw43_ll.h` resolves
from your own cyw43 link (the older STATIC `cyw43439_bt_sco_fix` target is still there for the portable core).

(Use a Bluetooth-capable cyw43 arch such as `pico_cyw43_arch_threadsafe_background` with `pico_btstack_cyw43`; `pico_cyw43_arch_none`
has no BT driver and will not link. BT-only apps without lwIP also need `add_compile_definitions(CYW43_LWIP=0)`.)
Keep `CYW43439_BT_SCO_FIX_CYW43` OFF with this target (the cyw43 binding is already part of it; the old STATIC
`cyw43439_bt_sco_fix` is `EXCLUDE_FROM_ALL`). `CYW43_THREAD_ENTER/EXIT` is recursive, so wrapping calls is harmless
when you are already on the async context. A complete, buildable consumer (CMakeLists + `main.c`, tested with pico-sdk 2.1.1 via both `add_subdirectory` and
`FetchContent`) is in `examples/minimal/`: it shows the full lifecycle (apply at `HCI_STATE_WORKING`, 1 Hz `poll` with reset callback, stats, log callback). It compiles; it has not been run on a board.

or fetch it at configure time:

```cmake
include(FetchContent)
FetchContent_Declare(cyw43439_btpatch
    GIT_REPOSITORY https://github.com/coroiu/cyw43439-btpatch.git
    GIT_TAG v0.3.6)
FetchContent_MakeAvailable(cyw43439_btpatch)
target_link_libraries(your_target PRIVATE pico_cyw43_arch_threadsafe_background cyw43439_bt_sco)
```

Then, from the cyw43 async context, after BT init and before any SCO use:

```c
#include "cyw43439_bt_sco_fix.h"
// pool fix + SCO-over-HCI (what you want for HFP audio):
cyw43439_bt_sco_apply_all_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);
// or only the crash fix:
// cyw43439_bt_sco_fix_apply_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);
```

For voice you also need BTstack's SCO-over-HCI settings (`ENABLE_SCO_OVER_HCI`, 120-byte host SCO
buffers, voice setting `0x60` CVSD / `0x63` mSBC) and a packet pump driven by `HCI_EVENT_SCO_CAN_SEND_NOW`; see
`SCO-OVER-HCI.md` and `firmware/` for a working reference.

**Ordering contract.** Apply only after the BT firmware is loaded and running (BTstack `HCI_STATE_WORKING`) and before the
first SCO link, from the cyw43 async context (inside `CYW43_THREAD_ENTER/EXIT` or a callback already on it; the wrappers take
no lock). Re-apply after any BT-core reset (or call `cyw43439_bt_sco_poll_cyw43()` at ~1 Hz, which detects the reset,
re-applies, clears the stats and optionally calls your callback). Applying while live is a no-op returning OK. Use
`cyw43439_sco_fix_result_str()` for log text and `cyw43439_bt_sco_probe_cyw43()` to distinguish "unsupported firmware"
from "not applied" / "applied". **Only call after the first `HCI_STATE_WORKING`.** Any backplane access (apply, probe, poll, stats, diag, `core_ready`) between
`cyw43_arch_init()` and the first BT power-on hard-faults (UsageFault, then a watchdog boot loop; measured by a consumer): the
cyw43 bus is not usable yet, so the not-ready results below cannot guard that window - use your own HCI-up flag. After
first power-on, BTstack `HCI_POWER_OFF/ON` does *not* reset the BT core and the patch survives it, so `poll`'s recovery is for a
genuine controller crash (the rare silent reset) or a chip power toggle, not for HCI power cycling.

**Not ready vs. no hooks (after first power-on):** before the first `HCI_STATE_WORKING` (or while HCI is powered off) the BT window reads as
garbage. `poll` then returns `NOT_READY` (and stays armed, so it recovers when the core returns), `apply*` returns
`ERR_NOT_READY` without writing, `probe` returns `CORE_DOWN`, and `read_stats`/`read_diag` set `valid = false` with zeroed
fields. `valid == true && active == false` means the core is up but the hooks are gone (reset). `debug_force_reset`
returns the probe state afterwards. `cyw43439_bt_sco_set_log_level(1)` makes the log callback also report successes
(`hci:tx installed`, `reset detected: patch re-applied`). A host-side logic test is in `tests/host_test.c`.

Healthy `hooks_mask` from `cyw43439_bt_sco_hci_read_diag_cyw43()` is `CYW43439_SCO_HOOKS_MASK_FULL` (0xBF). `poll` is
cheap (18 backplane reads, no writes) and safe in A2DP/idle too. To test recovery without a real reset, call
`cyw43439_bt_sco_debug_force_reset_cyw43()` (debug only, no SCO link up; it clears the patchram enable bits, which is what a
reset leaves, but is not a real core reset) and expect the next `poll` to return `RESET_RECOVERED`. Failures can be named per
hook via `cyw43439_bt_sco_set_log_callback()`. `CYW43439_BTPATCH_VERSION` and `cyw43439_btpatch_version()` give the version.

The patch lives in BT-core RAM, so re-apply it after any BT-core reset or firmware
re-download (applying again while it is live is a harmless no-op). The controller can reset itself
without telling the host; `cyw43439_bt_sco_hci_read_stats_cyw43()` reports `active == false` after
that, plus glitch counters (playback overflow/underrun, mic frames skipped) - see `SCO-OVER-HCI.md`. A portable core (`cyw43439_bt_sco_fix_apply`, bring your own backplane
word accessors) is available for non-pico-sdk hosts.

## Why it is not a `.hcd` rampatch

Other Broadcom/Infineon rampatches are `.hcd` files sent as HCI vendor commands during bring-up. pico-sdk has no hook for that on
the CYW43439 (it downloads the BT firmware over the backplane), and the running firmware rejects `Write_RAM`/`Read_RAM`
(status 0x12) and `Launch_RAM` (0x0C). So this library patches over the backplane after bring-up; see the section of the same
name in `SCO-OVER-HCI.md`.

## Why it targets one firmware build

The patches are sets of absolute addresses inside Infineon's BT-core firmware image — the
hook site, the pool-init routine, the pool's size word and pointer. Those move if the
firmware blob changes, so the patch is tied to the specific CYW43439 BT firmware bundled
with **pico-sdk 2.1.1** (BT-core ChipID `0x1545A9AF`). It verifies a signature at the
hook site before writing anything, so on any other firmware build it is a **safe no-op**,
never a corruption. The underlying bug is Infineon's and likely persists across builds;
only the addresses change, so the technique ports — see `FIX.md` for how to re-derive them.

## Layout

- `FIX.md` — root cause of the crash, the pool patch, usage, caveats, and an alternative fix.
- `SCO-OVER-HCI.md` — the voice-over-HCI hooks: what was wrong, the design, hook table, verification, limits.
- `src/` — the library (portable core + cyw43 binding + CMake; `cyw43439_bt_sco_hci_data.h` is generated).
- `findings/` — the reverse-engineering trail (how the bug was found).
- `memory-map.md` — the CYW43439 BT-core memory map learned along the way.
- `harness.md` + `firmware/` + `tools/` — the on-board test harness used to RE and
  validate the fix (and a starting point for patching other things on this chip).
  `tools/patch/` holds the hook sources (`*.S`), the stub generator and the trial scripts;
  `tools/e2e/` the record/play tooling.

## Provenance

Built to be consumed by the **[pico-link](https://github.com/coroiu/pico-link)** project, but it depends on nothing from it —
any RP2350 + CYW43439 project can use it as a standalone library.

## License & IP

Apache-2.0 (see `LICENSE`), chosen for the patent grant and broad reuse as a dependency.
Everything here is original work: our own redirect stub, install logic, reverse-engineering
notes, and firmware addresses recorded as facts. It contains **no** Infineon firmware code
or binaries.
