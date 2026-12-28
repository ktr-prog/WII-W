#!/bin/sh
# show the code before the first backtrace entry of the last OSPanic in a harness log
L=${1:-/tmp/run9.log}
B=$(grep -A4 OSPanic "$L" | grep " bt " | head -1 | sed 's/.*bt 0x//')
B2=$(grep -A5 OSPanic "$L" | grep " bt " | sed -n 2p | sed 's/.*bt 0x//')
S=$(printf "%x" $((0x$B - 0x60)))
python3 "$(dirname "$0")/dis_menu.py" $S 26
echo "--- caller"
python3 "$(dirname "$0")/dis_menu.py" $(printf "%x" $((0x$B2 - 0x30))) 13
