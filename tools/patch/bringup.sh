#!/bin/sh
# Reset board (the harness applies pool fix + SCO-over-HCI patches itself via the library at HCI WORKING), reconnect SLC + eSCO audio, verify mic frames flow. Retries (bring-up is flaky: sometimes the voice engine does not start).
D=$(cd "$(dirname "$0")" && pwd); ADDR=${ADDR:?set ADDR=xx:xx:xx:xx:xx:xx (your headset)}
export BT_PID=${BT_PID:-0x0009}
for try in 1 2 3 4; do
  python3 $D/cmd.py 3 "RESET" >/dev/null 2>&1; sleep 6
  python3 $D/cmd.py 12 "SLC $ADDR" >/dev/null
  python3 $D/cmd.py 8 "AUDIO ${CODEC:-cvsd}" | grep -q "up=1" || { echo "try $try: no audio"; continue; }
  sleep 2
  R=$(python3 $D/cmd.py 2 "STAT" | grep STAT | sed 's/.*rx_pkts=\([0-9]*\).*/\1/')
  if [ "${R:-0}" -gt 100 ]; then echo "bringup OK (try $try, rx_pkts=$R)"; exit 0; fi
  echo "try $try: no mic frames (rx_pkts=$R)"
done
echo "bringup FAILED"; exit 1
