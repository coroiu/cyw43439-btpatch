# cyw43439-btpatch

Makes Bluetooth voice calls (HFP over SCO/eSCO) work on the CYW43439 chip, as used on the Raspberry Pi RM2 module and boards built on it, such as the Pimoroni Pico Plus 2 W.

With the stock firmware, starting a voice link crashes the Bluetooth controller ([pico-sdk #1461](https://github.com/raspberrypi/pico-sdk/issues/1461)), and Infineon has no fix. This library patches the controller's firmware over the SDIO backplane. It needs no vendor toolchain. It also gets the voice data flowing over plain HCI SCO packets, which the stock firmware does not do either.

Target: the BT firmware that ships with **pico-sdk 2.1.1**. On any other firmware build the patch checks a signature, refuses with `ERR_SIGNATURE`, and writes nothing.

## What works

- Both directions of a real HFP call (microphone and playback) over HCI, with flow control.
- CVSD and transparent mSBC (wideband).
- No controller reset in the runs we did (details in `SCO-OVER-HCI.md`).

Verified on a Pimoroni Pico Plus 2 W with a Sony WH-1000XM3 and a WF-1000XM4 (this chip is the phone side, HFP AG), and on a custom RP2354 + RM2 board with a Mac (this chip is the headset, HFP HF, so the Mac gets a Bluetooth microphone). That is a narrow test: two headsets, one computer, two boards, one SCO link at a time.

**Not supported or not tested**

- Legacy SCO (HV3) links. Some headsets (for example a WH-1000XM4) accept only HV3 for CVSD, so check `link_type` in the Synchronous Connection Complete event and drop such a link. mSBC works on those headsets.
- Several SCO links at once, other headsets, mSBC audio quality by ear.
- One controller reset was seen in 15 early CVSD runs. We have not reproduced it.

## Install it

Two ways to deliver the patch. Pick one.

### A. Build-time (recommended)

The patch is baked into a copy of the pico-sdk firmware blob and installs itself inside the controller on every boot. You call nothing at run time.

```cmake
add_subdirectory(path/to/cyw43439-btpatch/src)
target_link_libraries(your_target PRIVATE pico_cyw43_arch_threadsafe_background cyw43439_bt_sco)
cyw43439_bt_sco_bake(your_target)
```

This needs a host C compiler, python3 and the arm-none-eabi binutils. The patched blob is generated in your build directory from the blob in your SDK. How it works: `tools/bake/README.md`.

### B. Run-time

Call the patch once after Bluetooth is up:

```c
#include "cyw43439_bt_sco_fix.h"

// in the cyw43 async context, after HCI_STATE_WORKING and before any SCO link:
cyw43439_bt_sco_apply_all_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);
```

Then call `cyw43439_bt_sco_poll_cyw43()` about once a second. It notices if the hooks have disappeared and applies them again. Use `cyw43439_bt_sco_fix_apply_cyw43()` instead of `apply_all` if you only want the crash fix.

Both options use the same CMake target. `examples/minimal/` is a complete consumer project (it builds, but has not been run on a board). To fetch the library instead of vendoring it:

```cmake
include(FetchContent)
FetchContent_Declare(cyw43439_btpatch
    GIT_REPOSITORY https://github.com/coroiu/cyw43439-btpatch.git
    GIT_TAG v0.4.0)
FetchContent_MakeAvailable(cyw43439_btpatch)
```

Use a Bluetooth-capable arch such as `pico_cyw43_arch_threadsafe_background` with `pico_btstack_cyw43`. `pico_cyw43_arch_none` has no BT driver. Apps without lwIP also need `add_compile_definitions(CYW43_LWIP=0)`.

## Use it for voice

The patch fixes the controller. Your application still needs BTstack's SCO-over-HCI settings (`ENABLE_SCO_OVER_HCI`, 120-byte host SCO buffers, voice setting `0x60` for CVSD or `0x63`/`0x43` for mSBC, `MAX_NR_CONTROLLER_SCO_PACKETS 6`) and a packet pump driven by `HCI_EVENT_SCO_CAN_SEND_NOW`. `SCO-OVER-HCI.md` explains this, and `firmware/` is a working reference.

## Check that it is active

`cyw43439_bt_sco_probe_cyw43()` returns `APPLIED` when the hooks are in. `cyw43439_bt_sco_hci_read_diag_cyw43()` reports `hooks_mask == 0xBF` (`CYW43439_SCO_HOOKS_MASK_FULL`) when all hooks are healthy.

Call these only after the first `HCI_STATE_WORKING`. Touching the backplane between `cyw43_arch_init()` and the first Bluetooth power-on hard-faults the chip. The full rules are in `API.md`.

## If the controller resets

A real controller reset stops all HCI traffic until the host re-initialises Bluetooth (which re-downloads the firmware). Re-applying the patch to a stopped controller does nothing. With a build-time patch, the re-downloaded blob carries the patch again. With the run-time patch you must apply it again after the re-initialisation, or let `poll` do it.

## Why firmware-specific

The patch is a set of absolute addresses inside Infineon's firmware: the hook site, the pool-init routine, the pool's size word. They move when the blob changes. The bug itself is probably in every build, so the technique ports, but the addresses need re-deriving. `FIX.md` shows how.

## What the bug is

It is a firmware panic, not a hardware fault. The controller's SCO audio-buffer pool is never created, because its size is meant to come from a config item that Infineon's config image leaves out. When SCO setup allocates its buffers, the allocator finds no pool and triggers a watchdog-reset assert. The fix redirects the allocator, through the firmware's own patchram unit, so it creates the pool on first use. Details and the exact patch: `FIX.md`.

## Files

- `API.md`: calling rules, error codes, diagnostics.
- `FIX.md`: root cause of the crash and the pool patch.
- `SCO-OVER-HCI.md`: the six voice hooks, the design, the limits.
- `src/`: the library.
- `tools/bake/`: the build-time baker.
- `findings/`, `memory-map.md`: how the bug was found, and the BT-core memory map.
- `harness.md`, `firmware/`, `tools/`: the on-board test harness used for the reverse engineering.

## Origin and license

Built for [pico-link](https://github.com/coroiu/pico-link), but it depends on nothing from it.

Apache-2.0 (`LICENSE`). Everything here is original work: our redirect stubs, install logic, notes, and firmware addresses recorded as facts. It contains no Infineon firmware code or binaries.
