# On-board harness (read/write/dump the BT core, reproduce + apply the fix)

`firmware/` is a small standalone RP2350 firmware used to reverse-engineer and test the
fix directly on hardware. It brings cyw43 + BTstack up to `HCI_STATE_WORKING`, exposes a
USB-CDC console, and lets you poke the CYW43439 BT core over the SDIO backplane. It is a
research/validation tool, not part of the shipped library — but it is the fastest way to
explore the chip or to patch something else.

## Backplane access

All BT-core addresses are reached at host address `0x19000000 + <BT-core addr>` via
`cyw43_ll_{read,write}_backplane_mem(&cyw43_state.cyw43_ll, 0x19000000 + addr, len, buf)`,
wrapped in `CYW43_THREAD_ENTER/EXIT`. Core console commands:

- `BTRD <hexaddr> <len 1..64>` — read; logs `BTRD <addr> = XX ..`
- `BTDUMP <hexaddr> <len>` — bulk read, 16 B/line
- `BTWR <hexaddr> <hexbytes>` — write; logs rc + bytes
- `FIXON` — apply the SCO fix on-chip via the library (`cyw43439_bt_sco_fix_apply_cyw43`)
- `RESET` — watchdog-reboot the BT core (recovers a wedged core; wipes RAM patches)

`firmware/main.c` carries many more experiment-specific commands (loopback poke repro,
probes, SCO config, liveness checks). They accreted during the investigation; treat
`main.c` as the source of truth for the current set rather than this list.

## Host tooling

`tools/bt-backplane/dump.py <addr> <len> <outfile>` dumps a BT-core region to a `.bin`
over the CDC link (claims one libusb CDC-Data handle; drains the boot backlog, sends,
reads, reassembles). To send individual console commands, use any line-based USB-CDC
sender (pyserial, `screen`, etc.) against the board's CDC port.

## Build + flash (Pimoroni Pico Plus 2 W)

- `export PICO_SDK_PATH=$PICO_SDK_PATH` (tested against pico-sdk 2.1.1).
- ARM GNU toolchain (e.g. `arm-none-eabi` 15.2). A Homebrew `arm-none-eabi-gcc` without
  newlib specs cannot build — set `-DCMAKE_ASM_COMPILER` explicitly if needed.
- `firmware/CMakeLists.txt` keeps `PICO_STDIO_USB_CONNECTION_WITHOUT_DTR=1` so the console
  is readable without a host asserting DTR.
- `cmake -B firmware/build firmware && cmake --build firmware/build`, then copy the
  `.uf2` to the mounted `RP2350` drive (BOOTSEL).

Note: this harness was developed against a locally-built pico-sdk 2.1.1; on a clean SDK
it should build as-is (an SDK-instrumentation shim used during development was removed).

## Bus rules (HARD)

- Use ONE CDC tool at a time — the interface is claimed exclusively.
- Send one command at a time with ~1 s gaps (the first sends after boot can be lost).
- Do reads/writes with Bluetooth audio IDLE, to avoid colliding with the BT
  shared-memory handshake.
- Writes are reversible by power cycle (a RAM patch is gone on reset); no brick risk, but
  a bad write can wedge BT until a reboot (`RESET` recovers it while the app is alive).
