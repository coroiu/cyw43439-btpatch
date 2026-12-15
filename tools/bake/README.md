# Baking the patch into the BT firmware blob (experimental)

Instead of applying the patch over the backplane at runtime, append our writes to the pico-sdk's own
`cyw43_btfw_43439.h` at build time so the controller comes up already patched. **Status: host side only; not yet
verified on hardware** (open question: does the core's start-up re-init the patch tables and wipe ours?).

    cc -I../../src bake_writes.c ../../src/cyw43439_bt_sco_fix.c ../../src/cyw43439_bt_sco_hci.c -o bake_writes
    ./bake_writes > writes.txt
    python3 bake_btfw.py --in $PICO_SDK_PATH/lib/cyw43-driver/firmware/cyw43_btfw_43439.h --writes writes.txt --out gen/cyw43_btfw_43439.h

Then put `gen/` first on the include path of the firmware target (see `BAKED_BLOB_DIR` in `firmware/CMakeLists.txt`).
The vendor blob is read from your own SDK and never stored in this repo. The runtime `apply` API is unchanged.
