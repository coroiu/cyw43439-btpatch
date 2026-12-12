# cyw43439-btpatch

A small, reusable patch that makes **HFP (SCO/eSCO voice)** work on the Infineon
**CYW43439** Bluetooth controller (Raspberry Pi RM2 module; e.g. the Pimoroni Pico
Plus 2 W). The vendor firmware crashes on SCO audio setup
([pico-sdk #1461](https://github.com/raspberrypi/pico-sdk/issues/1461)) and Infineon
has no fix. This patches the controller firmware at runtime, over the SDIO backplane,
with no vendor toolchain. License: Apache-2.0.

## Status

- **Root cause found and the crash fixed**, validated on hardware peer-free (loopback
  reproduction 3/3, 25-cycle soak with no leak). Confirmed by disassembly to cover both
  legacy SCO and **eSCO** (the link real HFP uses).
- **Not yet confirmed:** real HFP *audio* over a live peer link (the one test that needs
  a real headset). See `FIX.md`.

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
target_link_libraries(your_target cyw43439_bt_sco_fix)
```

or fetch it at configure time:

```cmake
include(FetchContent)
FetchContent_Declare(cyw43439_btpatch
    GIT_REPOSITORY https://github.com/coroiu/cyw43439-btpatch.git
    GIT_TAG v0.1.0)
FetchContent_MakeAvailable(cyw43439_btpatch)
target_link_libraries(your_target cyw43439_bt_sco_fix)
```

Then, from the cyw43 async context, after BT init and before any SCO use:

```c
#include "cyw43439_bt_sco_fix.h"
cyw43439_bt_sco_fix_apply_cyw43(&cyw43_state.cyw43_ll, CYW43439_SCO_POOL_DEFAULT);
```

The patch lives in BT-core RAM, so re-apply it after any BT-core reset or firmware
re-download. A portable core (`cyw43439_bt_sco_fix_apply`, bring your own backplane
word accessors) is available for non-pico-sdk hosts.

## Why it targets one firmware build

The patch is a set of absolute addresses inside Infineon's BT-core firmware image — the
hook site, the pool-init routine, the pool's size word and pointer. Those move if the
firmware blob changes, so the patch is tied to the specific CYW43439 BT firmware bundled
with **pico-sdk 2.1.1** (BT-core ChipID `0x1545A9AF`). It verifies a signature at the
hook site before writing anything, so on any other firmware build it is a **safe no-op**,
never a corruption. The underlying bug is Infineon's and likely persists across builds;
only the addresses change, so the technique ports — see `FIX.md` for how to re-derive them.

## Layout

- `FIX.md` — root cause, the patch, usage, caveats, and an alternative fix.
- `src/` — the library (portable core + cyw43 binding + CMake).
- `findings/` — the reverse-engineering trail (how the bug was found).
- `memory-map.md` — the CYW43439 BT-core memory map learned along the way.
- `harness.md` + `firmware/` + `tools/` — the on-board test harness used to RE and
  validate the fix (and a starting point for patching other things on this chip).

## Provenance

Built to be consumed by the **pico-link** project, but it depends on nothing from it —
any RP2350 + CYW43439 project can use it as a standalone library.

## License & IP

Apache-2.0 (see `LICENSE`), chosen for the patent grant and broad reuse as a dependency.
Everything here is original work: our own redirect stub, install logic, reverse-engineering
notes, and firmware addresses recorded as facts. It contains **no** Infineon firmware code
or binaries.
