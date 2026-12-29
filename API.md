# API notes

Header: `cyw43439_bt_sco_fix.h`. The cyw43 binding is part of the `cyw43439_bt_sco` target. A portable core (`cyw43439_bt_sco_fix_apply`, with your own backplane word accessors) exists for hosts that do not use the pico-sdk.

## When to call what

- Apply only after the BT firmware is running (BTstack `HCI_STATE_WORKING`) and before the first SCO link.
- Call from the cyw43 async context (inside `CYW43_THREAD_ENTER/EXIT` or a callback already on it). The wrappers take no lock. The lock is recursive, so wrapping again is harmless.
- Applying twice is a no-op that returns OK.
- **Do not touch the backplane before the first `HCI_STATE_WORKING`.** Any access (apply, probe, poll, stats, diag, `core_ready`) between `cyw43_arch_init()` and the first BT power-on hard-faults (UsageFault, then a watchdog boot loop). Use your own "HCI is up" flag.
- BTstack `HCI_POWER_OFF/ON` does not reset the BT core, and the patch survives it.

## Results

`cyw43439_sco_fix_result_str()` gives log text. `cyw43439_bt_sco_probe_cyw43()` tells "unsupported firmware" from "not applied" and "applied".

While HCI is powered off, or before the first `HCI_STATE_WORKING`, the BT window reads as garbage:

- `poll` returns `NOT_READY` and stays armed.
- `apply*` returns `ERR_NOT_READY` and writes nothing.
- `probe` returns `CORE_DOWN`.
- `read_stats` and `read_diag` set `valid = false` and zero the fields.

`valid == true && active == false` means the core is up but the hooks are gone.

## poll

`cyw43439_bt_sco_poll_cyw43()` checks 18 backplane words, writes nothing, and is safe during A2DP or idle. When it sees the hooks gone on five checks in a row it re-applies them, clears the stats and calls your reset callback. It returns `RESET_RECOVERED` in that case.

A backplane read now and then returns the value of the *previous* read, without a bus error (26 of 60 000 reads on our board, more often while voice runs, never twice in a row at one address). The cyw43 binding therefore reads every word until two reads agree. If you bring your own accessors for the portable core, do the same: otherwise `poll` can report a reset that did not happen, and a consumer that reacts by dropping the link cuts a healthy call.

Re-applying only helps while the controller still answers. See "If the controller resets" in the README.

## When a voice link ends

Call `cyw43439_bt_sco_link_closed_cyw43()` when a SCO/eSCO link has ended and no other is up. The hooks cannot see that the link is gone. Packets the controller took but had not credited yet would otherwise be credited on the next link, and they add up (BTstack logs "more packet slots freed then sent").

## Diagnostics

- `cyw43439_bt_sco_hci_read_diag_cyw43()`: `hooks_mask` (healthy value `0xBF`).
- `cyw43439_bt_sco_hci_read_stats_cyw43()`: `active`, plus glitch counters (playback overflow and underrun, mic frames skipped). `active == false` means the controller reset itself.
- `cyw43439_bt_sco_set_log_callback()` names failures per hook. `cyw43439_bt_sco_set_log_level(1)` also logs successes.
- `cyw43439_bt_sco_debug_force_reset_cyw43()`: debug only, no SCO link up. It clears the patchram enable bits, which is what a reset leaves, but is not a real core reset. The next `poll` should return `RESET_RECOVERED`.
- `CYW43439_BTPATCH_VERSION` and `cyw43439_btpatch_version()`.

A host-side logic test is in `tests/host_test.c`.
