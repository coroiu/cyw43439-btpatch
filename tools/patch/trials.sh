#!/bin/sh
# N trials of: bringup + 20 s playback; report whether the stream stayed alive and the glitch counters. usage: trials.sh [N] [secs]
D=$(cd "$(dirname "$0")" && pwd); export BT_PID=${BT_PID:-0x0009}; export PATH=${ARM_TOOLCHAIN_BIN:+$ARM_TOOLCHAIN_BIN:}$PATH
for i in $(seq 1 ${1:-5}); do
  $D/bringup.sh | tail -1
  python3 $D/glitch_test.py ${2:-20} | grep -E "COUNTERS|MSBC|RESET DETECTED|^t=" | tail -${TAILN:-12}
  echo "--- trial $i done"
done
