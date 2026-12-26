#!/bin/bash
# Nested-session harness (dwl nested in the current session).
# usage: nested-test.sh <shot-name>   (starts the session, takes a capture, stays running)
#        nested-test.sh stop          (stops ONLY what it started)
#
# Safety: a process is considered "ours" only if its binary is
# the dwl from this project or if it descends from it (walking /proc).
# The session compositor (old dwl, Hyprland, ...) and its clients are
# never touched, regardless of PID.
set -u
export XDG_RUNTIME_DIR=/run/user/1000
RT=/tmp/fxtest
PROJ_DWL="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)/dwl"
PIDS="$RT/pids"
NDDISPLAY="$RT/nested-display"
mkdir -p "$RT"

# --- does it belong to this project? walk up through parents to (at most) 10 levels
is_ours() {
	local p=${1:-} pp depth=0 exe
	while [ -n "$p" ] && [ "$p" != "0" ] && [ "$p" != "1" ] && [ "$depth" -lt 10 ]; do
		exe=$(readlink "/proc/$p/exe" 2>/dev/null) || return 1
		[ "$exe" = "$PROJ_DWL" ] && return 0
		pp=$(awk '/^PPid:/{print $2}' "/proc/$p/status" 2>/dev/null) || return 1
		p=$pp; depth=$((depth + 1))
	done
	return 1
}

# --- clients of our dwl (auto-appearing wallpaper etc.): direct descendants
ours_descendants() {
	local parent="$1"
	pgrep -P "$parent" 2>/dev/null || true
}

nested_display() { cat "$NDDISPLAY" 2>/dev/null || true; }

# the pid of OUR dwl (the $(nest_pid) file): started by this script, on
# the nested display. A project dwl running on hardware (the
# real session, e.g. tty1) is NOT ours and must not be touched.
nest_pid() { cat "$RT/nested.pid" 2>/dev/null || true; }

our_dwl_pid() {
	local p
	for p in $(pgrep -x dwl 2>/dev/null); do
		[ "$p" = "$(nest_pid)" ] && { echo "$p"; return 0; }
	done
	return 1
}

# a recorded PID is saved only if it is ours (project dwl or a client
# on our socket) — old pids can be recycled by the OS between runs
mine_pid() {
	local p=$1 d env_d
	[ -n "$p" ] || return 1
	kill -0 "$p" 2>/dev/null || return 1
	[ "$p" = "$(nest_pid)" ] && return 0
	is_ours "$p" && return 0
	d=$(nested_display); [ -n "$d" ] || return 1
	env_d=$(tr '\0' '\n' < "/proc/$p/environ" 2>/dev/null | sed -n 's/^WAYLAND_DISPLAY=//p')
	[ "$env_d" = "$d" ]
}

kill_ours() {
	local p d new env_d
	d=$(nested_display)
	# 1) the processes noted at startup (checked: they are ours)
	if [ -f "$PIDS" ]; then
		while read -r p; do
			mine_pid "$p" && kill "$p" 2>/dev/null
		done < "$PIDS"
	fi
	: > "$PIDS"
	# 2) our dwl, identified by binary, plus its swaybg/foot/alacritty
	#    descendants left over from a previous run
	for p in $(our_dwl_pid); do
		for new in $(pgrep -x swaybg 2>/dev/null) $(pgrep -x alacritty 2>/dev/null) $(pgrep -x foot 2>/dev/null); do
			is_ours "$new" && kill "$new" 2>/dev/null
		done
		kill "$p" 2>/dev/null
	done
	# 3) our dwl's clients, identified by its socket
	if [ -n "$d" ]; then
		for new in $(pgrep -x swaybg 2>/dev/null) $(pgrep -x alacritty 2>/dev/null) $(pgrep -x foot 2>/dev/null); do
			env_d=$(tr '\0' '\n' < "/proc/$new/environ" 2>/dev/null | sed -n 's/^WAYLAND_DISPLAY=//p')
			[ "$env_d" = "$d" ] && kill "$new" 2>/dev/null
		done
	fi
	sleep 1.5
	rm -f "$NDDISPLAY" "$RT/nested.pid"
}

stop() {
	kill_ours
	rm -f "$PIDS"
}

start() {
	# WAYLAND_DISPLAY is inherited from the shell that calls us; if missing,
	# we use the current session's socket (wayland-0)
	local AMB="${WAYLAND_DISPLAY:-wayland-0}"
	if [ -z "$AMB" ] || [ ! -S "$XDG_RUNTIME_DIR/$AMB" ]; then
		echo "Error: cannot find the ambient session (WAYLAND_DISPLAY='$AMB')" >&2
		return 1
	fi

	# existing sockets for diagnostics only
	ls -1 "$XDG_RUNTIME_DIR"/wayland-* 2>/dev/null | grep -v '\.lock$' | sort > "$RT/socks.before"

	# our dwl's pid is no longer passed through $() (it blocked there);
	# we find it again anyway by the binary path, `is_ours`
	rm -f "$RT/nested.pid"
	# library symbols, saved before startup: if the project is
	# rebuilt between the crash and the analysis, gdb no longer finds the libraries
	# (different build-id) and the backtrace shows only hex addresses
	bash "$(dirname "$0")/save-debug-symbols.sh" >/dev/null 2>&1 || true

	(
		cd "$(dirname "$PROJ_DWL")" || exit 1
		setsid nohup env WAYLAND_DISPLAY="$AMB" WLR_RENDERER=gles2 \
			WLR_PIXEL_FORMAT="${WLR_PIXEL_FORMAT:-xrgb8888}" ./dwl \
			>"$RT/dwl-run.log" 2>&1 </dev/null &
		echo $! > "$RT/nested.pid"
	)

	# the socket created by OUR dwl: we take it directly from the list of sockets
	# opened by the process (a wayland-N name can be inherited from a run
	# preceded by a crash, when the "new file" statistic no longer works)
	local d="" dpid="" i sock=""
	for _ in $(seq 60); do
		dpid=$(our_dwl_pid)
		if [ -n "$dpid" ]; then
			sock=$(ss -lxp 2>/dev/null | grep -F "pid=$dpid," \
				| grep -o "$XDG_RUNTIME_DIR/wayland-[0-9]*" | head -1)
			d=$(basename "${sock:-}")
		fi
		[ -n "$d" ] && break
		sleep 0.25
	done
	if [ -z "$d" ]; then
		echo "Error: our dwl did not create any socket" >&2
		tail -5 "$RT/dwl-run.log" >&2
		stop
		return 1
	fi
	printf '%s\n' "$d" > "$NDDISPLAY"
	sleep 2

	# the auto-appearing wallpaper comes from our dwl: we get rid of it
	for i in $(pgrep -x swaybg 2>/dev/null); do
		is_ours "$i" && kill "$i" 2>/dev/null
	done
	# wbg is the wallpaper configured in our dwl's autostart
	for i in $(pgrep -x wbg 2>/dev/null); do
		is_ours "$i" && kill "$i" 2>/dev/null
	done
	sleep 1

	export WAYLAND_DISPLAY="$d" XDG_CONFIG_HOME=${CLIENT_CONFIG_HOME:-/tmp/fxtest/altcfg}
	setsid nohup ${WALL_CMD:-swaybg -i "$HOME/Pictures/wallhaven-21dm1y.jpg" -m fill} \
		>"$RT/swaybg.log" 2>&1 &
	echo $! >> "$PIDS"
	sleep 2
	# MASTER_TERM_CMD starts a client before TERM_CMD (it becomes master)
	if [ -n "${MASTER_TERM_CMD:-}" ]; then
		setsid nohup ${MASTER_TERM_CMD} >"$RT/master.log" 2>&1 &
		echo $! >> "$PIDS"
		sleep 3
	fi
	if [ -z "${NO_TERM:-}" ]; then
		setsid nohup ${TERM_CMD:-alacritty} >"$RT/alt.log" 2>&1 &
		echo $! >> "$PIDS"
		sleep 6
	fi
}

case "${1:-}" in
	stop) stop; exit 0 ;;
	*) out="$1" ;;
esac

stop
: > "$PIDS"
start || exit 1

export WAYLAND_DISPLAY="$(nested_display)"
if timeout 12 grim "$RT/$out.png"; then
	echo "shot: $out.png"
else
	echo "GRIM FAILED on $WAYLAND_DISPLAY"; tail -3 "$RT/dwl-run.log"; exit 1
fi
echo "nested display: $WAYLAND_DISPLAY"
ours_dm=0
for p in $(our_dwl_pid); do is_ours "$p" && ours_dm=$((ours_dm + 1)); done
echo "nested dwl (project): $ours_dm   swaybg: $(pgrep -c -x swaybg 2>/dev/null || echo 0)  alacritty: $(pgrep -c -x alacritty 2>/dev/null || echo 0)  foot: $(pgrep -c -x foot 2>/dev/null || echo 0)"