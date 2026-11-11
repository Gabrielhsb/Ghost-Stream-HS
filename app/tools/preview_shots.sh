#!/bin/bash
# preview_shots.sh OUTDIR: restart the desktop preview against the stub engine and shoot every screen
# and stream state as PNGs (1280 wide).
set -e
OUT=${1:?outdir}; mkdir -p "$OUT"
T=$(cd "$(dirname "$0")" && pwd)
G="$T/gsd.sh"
pkill -f stub_engine.py 2>/dev/null || true
"$T/.venv/bin/python" "$T/stub_engine.py" > "$OUT/stub.log" 2>&1 &
sleep 0.5
"$G" stop >/dev/null 2>&1 || true
LLVM_CONFIG=/opt/homebrew/opt/llvm/bin/llvm-config "$G" start --app-dir "$T/../ps5-stream" | tail -1
shot() { "$G" shot "$OUT/$1.bmp" full >/dev/null; sips -s format png "$OUT/$1.bmp" --out "$OUT/$1.png" >/dev/null; sips -Z 1280 "$OUT/$1.png" >/dev/null; rm -f "$OUT/$1.bmp"; echo "$OUT/$1.png"; }
stub() { curl -s "127.0.0.1:9962/stub?$1" >/dev/null; }
"$G" wait 2500 >/dev/null
shot 01-waiting
stub viewer=1; "$G" wait 1500 >/dev/null
"$G" focus action >/dev/null; "$G" wait 900 >/dev/null
shot 02-ready
"$G" press confirm >/dev/null; "$G" wait 7000 >/dev/null
shot 03-live
stub obs=1; "$G" wait 2500 >/dev/null
shot 04-live-obs
"$G" focus tab:stats >/dev/null; "$G" wait 1500 >/dev/null
shot 05-stats
"$G" focus tab:settings >/dev/null; "$G" wait 800 >/dev/null
"$G" focus setting:codec:hevc >/dev/null; "$G" wait 900 >/dev/null
shot 06-settings-live
"$G" focus tab:stream >/dev/null; "$G" wait 600 >/dev/null
"$G" focus action >/dev/null; "$G" press confirm >/dev/null; "$G" wait 1500 >/dev/null
"$G" focus tab:settings >/dev/null; "$G" wait 800 >/dev/null
"$G" focus setting:bitrate:40 >/dev/null; "$G" wait 900 >/dev/null
shot 07-settings
"$G" focus tab:connect >/dev/null; "$G" wait 800 >/dev/null
"$G" focus connect:viewer >/dev/null; "$G" wait 1200 >/dev/null
shot 08-connect
"$G" logs | grep -i -E "error|exception|warn" | head -20 || true
