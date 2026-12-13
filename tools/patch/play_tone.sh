#!/bin/sh
# Bring the link up with all SCO-over-HCI patches and play the harness test tone to the headset for N seconds (default 15).
# Keep headset volume LOW. usage: tools/patch/play_tone.sh [seconds]
D=$(cd "$(dirname "$0")" && pwd); export BT_PID=${BT_PID:-0x0009}
export PATH=${ARM_TOOLCHAIN_BIN:+$ARM_TOOLCHAIN_BIN:}$PATH   # arm-none-eabi-gcc must be reachable (needed by gen_sco_hci.py, hook.py)
$D/bringup.sh | tail -1
python3 - "${1:-15}" <<'PY'
import importlib.util,time,os,sys
D=os.environ.get("D") or os.path.dirname(os.path.abspath("tools/patch/hook.py"))
s=importlib.util.spec_from_file_location("hook","tools/patch/hook.py"); h=importlib.util.module_from_spec(s); s.loader.exec_module(h)
c=h.Con(); c.cmd("TXTONE 1",0.2); c.cmd("TXEN 1",0.2); print("TONE ON",flush=True); time.sleep(float(sys.argv[1]))
c.cmd("TXTONE 0",0.3); print("TONE OFF",flush=True)
PY
