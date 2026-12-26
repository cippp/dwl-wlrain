#!/bin/bash
# Firefox Nightly for the compositing tests.
#
#   usage: firefox-nightly.sh [arguments for firefox]
#
# The profile is next to the executable (./profile), so it is at the same path.
# Autoupdate is enabled (from user.js), and devtools open in a tab, without
# separate windows — a popup would cover the screen and ruin the captures.
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
# Firefox Nightly is installed outside the repo (~100 MB):
#   tar -xJf firefox-nightly.tar.xz -C <dir> && mv <dir>/firefox <dir>/firefox-nightly
# FF_DIR can be overridden; by default, next to the project.
FF_DIR="${FIREFOX_NIGHTLY_DIR:-$HERE/../../tools/firefox-nightly}"
# canonical path: Firefox processes report their canonical argv[0], and
# the `pkill -f` below compares the cmdline string
if [ -d "$FF_DIR" ]; then
	FF_DIR=$(cd "$FF_DIR" && pwd)
fi
# the real profile sits next to Firefox (same path), so its settings and
# files are in one place; user.js (the template, versioned in the repo)
# is copied into it on first start
PROFILE="${FIREFOX_NIGHTLY_PROFILE:-$FF_DIR/profile}"
USER_JS_TEMPLATE="$HERE/firefox-profile/user.js"

mkdir -p "$PROFILE"
if [ -f "$USER_JS_TEMPLATE" ] && [ ! -f "$PROFILE/user.js" ]; then
	cp "$USER_JS_TEMPLATE" "$PROFILE/user.js"
fi

# An instance left over from the previous run (its compositor died, but
# Firefox shuts down slowly, in dozens of processes) makes the new instance either
# wait for the profile held with `-no-remote`, or fail at EGL
# (EGL_BAD_ALLOC): the harness then waits for a client in vain. We close what
# is left from this test installation (FF_DIR is in the project tree, not
# the user's browser) and wait for it to disappear.
pkill -f "$FF_DIR/" 2>/dev/null
for _ in $(seq 1 100); do
	pgrep -f "$FF_DIR/" >/dev/null || break
	sleep 0.1
done
pkill -9 -f "$FF_DIR/" 2>/dev/null
# A killed process no longer removes its profile lock: with it on disk,
# the new instance thinks Firefox is already running and exits without a window.
rm -f "$PROFILE/lock" "$PROFILE/.parentlock"

# Native Wayland (the compositor is wlroots, so the wayland protocol is preferred)
export MOZ_ENABLE_WAYLAND=1
# no crash reporter dialogs
export MOZ_CRASHREPORTER_DISABLE=1
export MOZ_DISABLE_AUTO_SAFE_MODE=1

exec "$FF_DIR/firefox" -profile "$PROFILE" -no-remote "$@"
