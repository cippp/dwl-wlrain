#!/bin/bash
# Repro: the border ring on the corner ARC, for a Firefox client
# (content in a subsurface) vs. a simple client (test_window).
#
#   tools/repro-corner-ring.sh [nested|headless]
#
# Measures the border pixels (the focus color, teal 0,85,119) in the corner's
# arc band: between the corner_radius (12) and corner_radius+bw (13) radii
# from the arc center, i.e. exactly the 1 px ring.
#
# Expected result: the simple client shows the complete ring, Firefox
# covers it with content (its clip radius is ~13, so it overlaps the ring).
set -u
cd "$(dirname "$0")/.."

MODE="${1:-nested}"
TW="$(pwd)/tools/test_window"

echo "== mode: $MODE =="

if [ "$MODE" = "headless" ]; then
    export WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1
    unset WAYLAND_DISPLAY
else
    export WLR_BACKENDS=wayland
fi
export LIBGL_ALWAYS_SOFTWARE=1 XDG_RUNTIME_DIR="${XDG_RUNTIME_DIR:-/run/user/1000}"
export DWL_TEST_CONTROL=1

./dwl > /tmp/opencode/repro-dwl.log 2>&1 &
DWL_PID=$!
sleep 4

SOCK=$(python3 - <<'PY'
import os, re
d = os.environ.get("XDG_RUNTIME_DIR", "/run/user/1000")
ns = [f for f in os.listdir(d) if re.match(r"wayland-\d+$", f)]
print(sorted(ns, key=lambda f: int(f.split("-")[1]))[-1] if ns else "")
PY
)
[ -n "$SOCK" ] || { echo "could not find the Wayland socket"; kill $DWL_PID; exit 1; }
echo "socket: $SOCK"

export WAYLAND_DISPLAY="$SOCK" GDK_BACKEND=wayland MOZ_ENABLE_WAYLAND=1

# 1) simple client (content in the main buffer)
"$TW" --color 0000ff --size 400x300 > /dev/null 2>&1 &
SIMPLE=$!
sleep 2
# 2) Firefox (content in a subsurface)
"$(dirname "$TW")/../tools/firefox-nightly.sh" > /tmp/opencode/repro-ff.log 2>&1 &
FF=$!
sleep 14

# move the Firefox client to the center, so its corner is on the background
python3 - <<'PY'
import socket, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(10)
s.connect("/tmp/dwl-test-control.sock")
def cmd(c, w=10):
    s.sendall((c + "\n").encode()); t0 = time.time()
    while time.time() - t0 < w:
        s.settimeout(0.3)
        try:
            d = s.recv(65536)
            if d: return d.decode().strip()
        except Exception: pass
    return "TIMEOUT"
print(cmd("frame_stats"))
# the Firefox client is client 2 (0 = simple, 1 = Firefox, in spawn order)
print(cmd("float 1 1")); print(cmd("move 1 300 200")); print(cmd("resize 1 500 350"))
PY
sleep 2

# capture: through the control channel (dump_framebuffer) — it also works in
# nested, where grim cannot (nested is a window in the host session)
python3 - <<'PY'
import socket, time
s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
s.settimeout(20)
s.connect("/tmp/dwl-test-control.sock")
def cmd(c, w=20):
    s.sendall((c + "\n").encode()); t0 = time.time()
    while time.time() - t0 < w:
        s.settimeout(0.3)
        try:
            d = s.recv(65536)
            if d: return d.decode().strip()
        except Exception: pass
    return "TIMEOUT"
print("settle:", cmd("settle"))
print("dump:", cmd("dump_framebuffer WL-1 /tmp/opencode/repro-shot.ppm"))
PY
sleep 1

python3 - <<'PY'
import numpy as np
from PIL import Image
a = np.asarray(Image.open("/tmp/opencode/repro-shot.ppm").convert("RGB"), dtype=np.int16)
teal = (np.abs(a[:, :, 0]) < 45) & (np.abs(a[:, :, 1] - 85) < 40) & (np.abs(a[:, :, 2] - 119) < 40)
Y, X = np.mgrid[0:a.shape[0], 0:a.shape[1]]
# top-left corner of the Firefox client, moved to (300,200)
cx, cy = 300 + 13, 200 + 13
r = np.sqrt((X - cx) ** 2 + (Y - cy) ** 2)
band = (X <= cx) & (Y <= cy) & (r >= 12.0) & (r <= 13.6)
print("border pixels on arc: %d of %d" % ((teal & band).sum(), band.sum()))
PY

kill $SIMPLE $FF $DWL_PID 2>/dev/null
wait 2>/dev/null
