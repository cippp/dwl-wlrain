#!/bin/bash
# Run dwl (nested, in the current session) with the library symbols
# saved beforehand, so a later crash can be analyzed.
#
#   usage: run-dwl.sh [arguments for dwl]
#
# It is exactly what nested-test.sh does, but without the harness: it just starts dwl and
# saves the symbols. For tests with clients and captures, use
# ../tools/nested-test.sh.
set -u
export XDG_RUNTIME_DIR=${XDG_RUNTIME_DIR:-/run/user/1000}
# the tree this script lives in (dwl/tools -> the root with both forks), so a
# copy or a worktree runs its own binaries
PROJ="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
HERE=$(cd "$(dirname "$0")" && pwd)

# library symbols, saved before startup: if the project is
# rebuilt between the crash and the analysis, gdb no longer finds the libraries
# (different build-id) and the backtrace shows only hex addresses
bash "$HERE/save-debug-symbols.sh" || true

cd "$PROJ/dwl" || exit 1
exec env WLR_RENDERER="${WLR_RENDERER:-gles2}" \
	WLR_PIXEL_FORMAT="${WLR_PIXEL_FORMAT:-xrgb8888}" \
	./dwl "$@"
