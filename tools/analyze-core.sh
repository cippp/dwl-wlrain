#!/bin/bash
# Analyze a dwl core dump, using the saved library copies from
# save-debug-symbols.sh (the build-id must match the one in the core).
#
#   usage: analyze-core.sh <PID>
#
# Why it is needed: when the project is rebuilt between the crash and the analysis, gdb
# no longer finds the libraries (different build-id) and the backtrace shows only
# hex addresses. The saved copies have the original build-id, so the symbols
# resolve.
#
# Method: the load address of each library is taken from the core's
# NT_FILE section, and the symbol file (.debug) is added at that
# address - the only reliable method for deleted/rebuilt libraries.
# The executable is not loaded from the build (it would load the new libraries, with other
# addresses), but from the saved copy.
set -u
RT=${FXTEST_DEBUG_DIR:-/tmp/fxtest/debug}
PROJ=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${FXTEST_CORE_OUT:-${RT}/core-analyze.dump}
mkdir -p "$(dirname "$OUT")"

pid="${1:-}"
[ -n "$pid" ] || { echo "usage: $0 <PID>"; exit 1; }

coredumpctl dump "$pid" -o "$OUT" >/dev/null 2>&1 \
	|| { echo "cannot extract the core for PID $pid"; exit 1; }
echo "core extracted: $OUT"

# saved libraries: <name>.<build-id>.debug
shopt -s nullglob
declare -A dbg=()
for f in "$RT"/*.debug; do
	base=$(basename "$f" | sed 's/\.debug$//')
	name=${base%.*}   # strip the build-id
	[ -n "${dbg[$name]:-}" ] && continue
	dbg["$name"]="$f"
done

# load address of each library, from NT_FILE
ntfile=$(readelf -n "$OUT" 2>/dev/null | sed -n '/NT_FILE/,/^$/p')
declare -A addrs=()
while read -r b a; do
	[ -n "${b:-}" ] || continue
	[ -n "${addrs[$b]:-}" ] && continue
	addrs["$b"]="$a"
done < <(echo "$ntfile" | awk '
	/0x[0-9a-f]+[[:space:]]+0x[0-9a-f]+/ { addr = $1 }
	/^\t*\// { n = $0; sub(/^.*\//, "", n); print n, addr }
')

args=()
for name in "${!dbg[@]}"; do
	addr="${addrs[$name]:-}"
	if [ -n "$addr" ]; then
		args+=(-ex "add-symbol-file ${dbg[$name]} $addr")
	else
		args+=(-ex "add-symbol-file ${dbg[$name]}")
	fi
done

# the executable: from the saved copy (not from the build), so it does not pull in the new
# libraries with different addresses
exe="$PROJ/dwl/dwl"
saved_exe=$(ls "$RT"/dwl.*.debug 2>/dev/null | head -1)
[ -n "$saved_exe" ] && exe="${saved_exe%.debug}"

gdb -batch \
	-ex "set debuginfod enabled off" \
	-ex "file $exe" \
	"${args[@]}" \
	-ex "core-file $OUT" \
	-ex "bt full" \
	-ex "info registers rip rsp rbp rax rdi rsi" \
	-ex "thread apply all bt 10" 2>&1 \
	| grep -vE "^warning: |^$|Reading symbols|no debugging symbols|Build-id of|^\[New LWP|^\[Thread|^This GDB|^Enable |^Debuginfod|^To make|^add symbol table|exec file is newer"
