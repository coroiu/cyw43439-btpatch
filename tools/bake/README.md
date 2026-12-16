# Build-time patch: bake the SCO fix into the BT firmware download

Instead of calling `cyw43439_bt_sco_apply_all_cyw43()` after the controller is up, the patch can be installed **inside
the BT core during boot** by a patched copy of the pico-sdk's own firmware blob (`cyw43_btfw_43439.h`). The runtime API
stays (see below); this is an alternative delivery, generated locally at build time. The vendor blob is read from your
SDK and the patched copy stays in your build tree; this repo never contains or ships vendor data.

    # CMake, after pico_sdk_init() and add_subdirectory/FetchContent of this repo
    cyw43439_bt_sco_bake(my_app)              # optional: POOL 1conn|default|3conn

Needs a host C compiler, python3 and the arm-none-eabi binutils (as, ld, objcopy). `firmware/` shows it
(`-DBTPATCH_BAKE=ON`). Hardware-verified on a Pimoroni Pico Plus 2 W, pico-sdk 2.1.1: after boot with **no** runtime
apply, `cyw43439_bt_sco_probe()` reports APPLIED and `read_diag().hooks_mask == 0xBF`.

## How it works

* The blob is a list of `(len, addr, type, data)` records written straight into BT-core memory before the core starts.
* Writes to the patchram **target/enable registers** (0x310000+) from the host at download time are lost: the ROM
  re-initialises them during boot (`0x4908` zeroes the enable bitmap, then the vendor's 19 patches are applied from OTP).
  Patch RAM at 0xD0000-0xD0FFF (the low part) does persist, but not the upper 0xD6000+ at download time.
* The ROM's own boot applies the vendor patches, and slot 17 (ROM `0xB4AE`) redirects into vendor code at `0xD0C44`.
  The baker verifies the 8 bytes of that vendor stub (`0xD02C4`) and rewrites its `b.w 0xD0C44` to `b.w <detour>`.
  The detour (code at `0xD0D00`) runs a small installer *inside the core*, then continues to `0xD0C44`.
* The installer first checks whether our enable bits (0x310208) are already set and returns at once if so; otherwise it
  replays the exact write list the run-time library produces (the host tool `bake_writes` records it by running the
  library's own `apply_all` against a fake backplane, so baked and run-time patches cannot drift).
* The table of writes lives at `0xD2000`. **Our records must be placed at the front of the blob**: records appended after
  the vendor's last record are silently truncated after ~250 bytes (observed, cause not understood).
* If the vendor blob differs from pico-sdk 2.1.1 (the 8-byte check fails) the baker refuses, so a changed SDK cannot be
  silently mis-patched.

## Interaction with the runtime API

With a baked blob you do not need to call `apply_*` or `poll`. If you do, `apply_*` sees the hooks installed and returns OK without writing. The runtime API stays for anyone who does not bake.

A real controller reset (tested by forcing one) stops HCI until the host re-initialises Bluetooth. The re-download brings the baked patch back (`hooks_mask` 0xBF) with no run-time call. `poll` cannot revive a stopped controller.

## Files

* `bake_writes.c`: host tool; prints the library's write list.
* `boot_installer.py`: assembles the detour + installer (needs arm-none-eabi-as/ld/objcopy).
* `bake_btfw.py`: reads the SDK header, checks it, writes the patched header (`--mode direct` and `--fill/--canary` are
  diagnostics used to find the constraints above).
