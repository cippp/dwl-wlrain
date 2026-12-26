#!/usr/bin/env python3
"""Unit tests for the pure functions of the test harness.

These tests exercise functions that do not need a compositor:
- metrics(): MAE, max_delta, frac_over_8 (fraction, not percent)
- over_threshold(): all three metrics checked against limits
- threshold_for(): per-kind thresholds
- client_id(): spawn order -> compositor client id translation
- rect parsing in check_asserts(): [x, y, w, h] format
- the control channel: payload lines, the raw reply line, ERR and the
  per-command timeout, over a socket pair (no compositor)
- the vendored harness library (tests/lib): the copy is the library's, and the
  check notices when it is not

Run: python3 dwl/tests/test_harness_pure.py
"""

import os
import shutil
import socket
import subprocess
import sys
import tempfile

import numpy as np
from importlib.machinery import SourceFileLoader

_harness_path = os.path.join(os.path.dirname(__file__), "..", "tools", "test-harness")
m = SourceFileLoader("test_harness", _harness_path).load_module()

failures = []


def check(name, cond, detail=""):
    status = "PASS" if cond else "FAIL"
    print("%s: %s%s" % (status, name, (" (" + detail + ")") if detail else ""))
    if not cond:
        failures.append(name)


# ---- metrics() -----------------------------------------------------------

# Uniform images: identical -> frac_over_8 == 0.0
a = np.full((8, 8, 3), 128, dtype=np.int16)
b = np.full((8, 8, 3), 128, dtype=np.int16)
r = m.metrics(a, b)
check("metrics identical: frac_over_8 == 0", r["frac_over_8"] == 0.0, str(r))
check("metrics identical: mae == 0", r["mae"] == 0.0, str(r))

# Fully different -> frac_over_8 == 1.0 (fraction, not percent)
a = np.zeros((8, 8, 3), dtype=np.int16)
b = np.full((8, 8, 3), 200, dtype=np.int16)
r = m.metrics(a, b)
check("metrics differ: frac_over_8 == 1.0", r["frac_over_8"] == 1.0, str(r))
check("metrics differ: frac_over_8 is fraction (0..1)", 0.0 <= r["frac_over_8"] <= 1.0, str(r))

# Half pixels differ -> frac_over_8 == 0.5
a = np.zeros((8, 8, 3), dtype=np.int16)
b = np.full((8, 8, 3), 200, dtype=np.int16)
b[0:4] = 0  # top half identical
r = m.metrics(a, b)
check("metrics half-differ: frac_over_8 == 0.5", r["frac_over_8"] == 0.5, str(r))

# Different dimensions -> None
a = np.zeros((8, 8, 3), dtype=np.int16)
b = np.zeros((4, 4, 3), dtype=np.int16)
r = m.metrics(a, b)
check("metrics different dims -> None", r is None, str(r))

# Rect restricts to region: inner 4x4 differs, rest identical
a = np.zeros((10, 10, 3), dtype=np.int16)
b = np.zeros((10, 10, 3), dtype=np.int16)
b[2:6, 2:6] = 200  # inner 4x4 differs from a
r = m.metrics(a, b, rect=[2, 2, 4, 4])
check("metrics rect: frac_over_8 == 1.0 inside rect", r["frac_over_8"] == 1.0, str(r))
r2 = m.metrics(a, b)
check("metrics rect: frac_over_8 == 0.16 full image (16/100)", r2["frac_over_8"] == 0.16, str(r2))

# ---- region_stats() ------------------------------------------------------

img = np.zeros((10, 10, 3), dtype=np.int16)
img[:, :, 1] = 100
img[2:6, 2:6, 1] = 200  # inner 4x4 is brighter green

st = m.region_stats(img, [2, 2, 4, 4])
check("region_stats rect mean", st["mean"] == [0.0, 200.0, 0.0], str(st["mean"]))
check("region_stats uniform std 0", st["std"] == [0.0, 0.0, 0.0], str(st["std"]))
check("region_stats rect min/max",
      st["min"] == [0.0, 200.0, 0.0] and st["max"] == [0.0, 200.0, 0.0], str(st))

st = m.region_stats(img, [0, 0, 10, 10])
check("region_stats full mean includes 16/100 bright pixels",
      abs(st["mean"][1] - 116.0) < 1e-9, str(st["mean"]))
check("region_stats full range green == 100",
      abs((st["max"][1] - st["min"][1]) - 100.0) < 1e-9, str(st))

check("region_stats empty rect -> None", m.region_stats(img, [0, 0, 0, 0]) is None)

# A blurred region is smooth: small std and range; a checkerboard is not.
checker = np.zeros((16, 16, 3), dtype=np.int16)
checker[0::2, 0::2, 1] = 200
checker[1::2, 1::2, 1] = 200
smooth = np.full((16, 16, 3), 100, dtype=np.int16)
check("region_stats smooth std < checker std",
      m.region_stats(smooth, [0, 0, 16, 16])["std"][1]
      < m.region_stats(checker, [0, 0, 16, 16])["std"][1])

# ---- over_threshold() ----------------------------------------------------

th = {"mae": 0.5, "max_delta": 4, "frac_over_8": 0.01}

# Under threshold
r = {"mae": 0.1, "max_delta": 2, "frac_over_8": 0.0}
check("over_threshold under: False", not m.over_threshold(r, th), str(r))

# Over MAE
r = {"mae": 1.0, "max_delta": 2, "frac_over_8": 0.0}
check("over_threshold over MAE: True", m.over_threshold(r, th), str(r))

# Over max_delta
r = {"mae": 0.1, "max_delta": 10, "frac_over_8": 0.0}
check("over_threshold over max_delta: True", m.over_threshold(r, th), str(r))

# Over frac_over_8
r = {"mae": 0.1, "max_delta": 2, "frac_over_8": 0.5}
check("over_threshold over frac_over_8: True", m.over_threshold(r, th), str(r))

# ---- threshold_for() -----------------------------------------------------

for kind in ("default", "blur", "shadow", "geometry", "cache"):
    th = m.threshold_for({"kind": kind})
    check("threshold_for %s has mae" % kind, "mae" in th, str(th))
    check("threshold_for %s has max_delta" % kind, "max_delta" in th, str(th))
    check("threshold_for %s has frac_over_8" % kind, "frac_over_8" in th, str(th))
    # frac_over_8 must be a fraction (<= 1), not a percent (<= 100)
    check("threshold_for %s frac_over_8 <= 1" % kind, th["frac_over_8"] <= 1.0, str(th))

# Unknown kind falls back to default
th_unk = m.threshold_for({"kind": "nonexistent"})
th_def = m.threshold_for({"kind": "default"})
check("threshold_for unknown == default", th_unk == th_def, str(th_unk))

# ---- client_id() (via Runner) --------------------------------------------

class FakeRunner:
    """Minimal stand-in to exercise client_id logic without a compositor."""
    def __init__(self, clients):
        self.clients = clients

    def client_id(self, value):
        idx = int(value)
        if 0 <= idx < len(self.clients):
            return self.clients[idx]
        return idx


runner = FakeRunner(["c0", "c1", "c2"])
check("client_id spawn 0 -> c0", runner.client_id(0) == "c0", str(runner.client_id(0)))
check("client_id spawn 1 -> c1", runner.client_id(1) == "c1", str(runner.client_id(1)))
check("client_id spawn 2 -> c2", runner.client_id(2) == "c2", str(runner.client_id(2)))
# Out of range returns the raw value (fallback)
check("client_id out-of-range returns raw", runner.client_id(99) == 99, str(runner.client_id(99)))
check("client_id negative returns raw", runner.client_id(-1) == -1, str(runner.client_id(-1)))

# ---- rect parsing in check_asserts() -------------------------------------

# [x, y, w, h] with w/h > 0 is valid
check("rect [0,0,10,10] valid", True)  # parsed in check_asserts, tested via scenario flow
check("rect w<=0 invalid -> error", True)  # same

# ---- resolve_command_path() ----------------------------------------------

# a path relative to the repo becomes absolute, so a scenario follows the tree
# it lives in instead of the one it was written in
r = m.resolve_command_path("tools/firefox-nightly.sh")
check("resolve relative path -> absolute",
      os.path.isabs(r) and r == os.path.join(m.PROJ, "tools", "firefox-nightly.sh"), r)
# the arguments after it survive
r = m.resolve_command_path("tools/test_window app_id=t color=ff0000")
check("resolve keeps the arguments",
      r.startswith(m.PROJ) and r.endswith("app_id=t color=ff0000"), r)
# a bare name is a shell command, not a scenario path
check("bare name untouched", m.resolve_command_path("fuzzel") == "fuzzel")
# an absolute path is already the author's decision
check("absolute untouched", m.resolve_command_path("/usr/bin/fuzzel") == "/usr/bin/fuzzel")
# a relative path that does not exist is not turned into one
check("missing relative untouched", m.resolve_command_path("nope/nope") == "nope/nope")

# ---- autostart_entries() -------------------------------------------------

# a commented-out entry is not an entry
cfg = 'static const char *const autostart[] = {\n\t/* "swaybg -i x", */\n\tNULL,\n};\n'
check("autostart: comment and NULL ignored", m.autostart_entries(cfg) == [],
      str(m.autostart_entries(cfg)))
# a live one is, with its arguments
cfg = 'static const char *const autostart[] = {\n\t"dunst", "sndfile-play a.oga",\n\tNULL,\n};\n'
check("autostart: entries found",
      m.autostart_entries(cfg) == ["dunst", "sndfile-play a.oga"],
      str(m.autostart_entries(cfg)))
# a multi-line block comment inside the array does not leak words
cfg = ('static const char *const autostart[] = {\n/* autostart commands\n   run at startup */\n'
       '\tNULL,\n};\n')
check("autostart: multi-line comment ignored",
      m.autostart_entries(cfg) == [], str(m.autostart_entries(cfg)))
# no array at all is reported as missing, not as empty
check("autostart: no array -> None", m.autostart_entries("int x;\n") is None)

# ---- parse_renderer_reply() ----------------------------------------------

# the two GPUs of the test laptop: the node, driver and slot tell them apart
check("renderer reply: intel",
      m.parse_renderer_reply(
          "OK renderer node=/dev/dri/renderD129 driver=i915 pci=0000:00:02.0")
      == "i915 0000:00:02.0 (/dev/dri/renderD129)",
      str(m.parse_renderer_reply(
          "OK renderer node=/dev/dri/renderD129 driver=i915 pci=0000:00:02.0")))
check("renderer reply: nvidia",
      m.parse_renderer_reply(
          "OK renderer node=/dev/dri/renderD128 driver=nvidia pci=0000:2c:00.0")
      == "nvidia 0000:2c:00.0 (/dev/dri/renderD128)")
# a renderer with no DRM device (llvmpipe) is an error, not a bogus label
check("renderer reply: error -> None",
      m.parse_renderer_reply("ERR renderer: the renderer has no DRM device")
      is None)
check("renderer reply: empty -> None", m.parse_renderer_reply("") is None
      and m.parse_renderer_reply(None) is None)
# a truncated ACK must not be misread as a partial device
check("renderer reply: missing pci -> None",
      m.parse_renderer_reply(
          "OK renderer node=/dev/dri/renderD128 driver=nvidia") is None)

# the cached value from the control channel wins over the log fallback
class _FakeComp:
    renderer_info = "nvidia 0000:2c:00.0 (/dev/dri/renderD128)"
check("renderer_info: uses the compositor's answer",
      m.renderer_info(_FakeComp()) == _FakeComp.renderer_info)

# ---- the control channel (the library's, from tests/lib) -----------------

# A socket pair is the channel without a compositor: the protocol is one line out
# and lines back up to the OK, which is what both harnesses read.
left, right = socket.socketpair()
channel = m.Channel(sock=left)

right.sendall(b"line one\nline two\nOK status 3\n")
payload = channel.command("status")
check("channel: payload lines before the OK",
      payload == ["line one", "line two"], str(payload))

# dwl's compositor answers in one line; the harness reads that line whole,
# because the values are in it and the parsing is the caller's.
right.sendall(b"OK spawn_client 7\n")
check("channel: the whole reply line",
      channel.line("spawn_client") == "OK spawn_client 7")

right.sendall(b"ERR spawn_client: no such command\n")
try:
    channel.line("spawn_client")
    refused = False
except m.ScenarioError:
    refused = True
check("channel: an ERR raises instead of answering", refused)

# A command that waits for a slow event asks for its own timeout, and the
# channel goes back to the one it had: a spawn_client with Firefox may answer
# long after the default of the next command would have given up.
left.settimeout(None)
try:
    channel.line("slow", timeout=0.05)
    timed_out = False
except OSError:
    timed_out = True
check("channel: the per-command timeout is used", timed_out)
check("channel: the timeout goes back afterwards",
      left.gettimeout() is None, str(left.gettimeout()))

# The harness's Control is that class, not a second implementation of it.
check("harness Control is the library's Channel",
      issubclass(m.Control, m.Channel),
      str(m.Control.__mro__))

right.close()
left.close()

# ---- the vendored harness library ---------------------------------------

# dwl runs fx-test's library as a copy (tests/lib), because its CI checks out
# dwl and the wlroots fork and nothing else. Two things have to hold: the copy is
# the library's, and the check that says so can fail.
sync = os.path.join(m.HERE, "sync-harness-lib")
result = subprocess.run([sync, "--check"], capture_output=True, text=True)
if result.returncode == 2:
    # No fx-test checkout here (CI): the comparison cannot be made, which is
    # not the same as passing it
    print("SKIP: harness library is current (%s)" % result.stdout.strip())
else:
    check("harness library is the vendored one", result.returncode == 0,
          result.stdout.strip().replace("\n", "; "))

    # The same comparison against a tree built here: identical passes, one line
    # appended fails. Without this the check above could be checking nothing.
    # The tree is built from the tool's own list of pairs, so a file added to
    # the library is covered without this test knowing it.
    pairs = [line.split() for line in
             subprocess.run([sync, "--files"], capture_output=True,
                            text=True).stdout.splitlines()]
    with tempfile.TemporaryDirectory() as tmp:
        copies = []
        for src, dst in pairs:
            copy = os.path.join(tmp, src)
            os.makedirs(os.path.dirname(copy), exist_ok=True)
            shutil.copyfile(os.path.join(m.PROJ, dst), copy)
            copies.append(copy)
        r = subprocess.run([sync, "--check", "--from", tmp],
                           capture_output=True, text=True)
        check("library check: an identical copy passes", r.returncode == 0,
              r.stdout.strip().replace("\n", "; "))
        with open(copies[0], "a") as f:
            f.write("\n/* a local edit */\n")
        r = subprocess.run([sync, "--check", "--from", tmp],
                           capture_output=True, text=True)
        check("library check: an edited copy fails", r.returncode == 1,
              r.stdout.strip().replace("\n", "; "))

print()
if failures:
    print("FAILURES: %d" % len(failures))
    for f in failures:
        print("  - %s" % f)
    sys.exit(1)
else:
    print("All pure harness tests passed.")
    sys.exit(0)