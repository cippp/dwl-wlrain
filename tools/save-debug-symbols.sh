#!/bin/bash
# Save dwl's libraries (with symbols) and their build-id, so a later crash
# can be analyzed even if the project is rebuilt between
# the crash and the analysis.
#
#   usage: save-debug-symbols.sh
#
# Why: gdb resolves symbols by build-id. If wlroots is rebuilt
# (new build-id), the remaining core has deleted libraries, and the backtrace shows
# only hex addresses. The copies here keep the original build-id.
#
# Run automatically by nested-test.sh before starting the session.
set -u
RT=${FXTEST_DEBUG_DIR:-/tmp/fxtest/debug}
PROJ="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
mkdir -p "$RT"

save() {
	local f="$1"
	[ -f "$f" ] || return 0
	local id base
	id=$(readelf -n "$f" 2>/dev/null | awk '/Build ID/ {print $3}')
	[ -n "$id" ] || id=no-build-id
	base=$(basename "$f")
	cp -f "$f" "$RT/$base.$id"
	objcopy --only-keep-debug "$f" "$RT/$base.$id.debug" 2>/dev/null || true
	echo "  $base build-id=$id"
}

save "$PROJ/wlroots/build/libwlrain-0.21.so"
save "$PROJ/dwl/dwl"

# an index, so analyze-core.sh knows which libraries exist
ls -1 "$RT"/*.stripped >/dev/null 2>&1 || true
{
	echo "# saved at $(date -Is)"
	for f in "$RT"/*.debug; do
		[ -f "$f" ] || continue
		echo "$(basename "$f") $(readelf -n "$f" 2>/dev/null | awk '/Build ID/ {print $3}')"
	done
} > "$RT/index.txt"
