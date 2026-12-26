.POSIX:
.SUFFIXES:

include config.mk

# Which configuration to compile in. `make` builds with the config you use
# (configs/user/config.h), `make CONFIG=test` with the reference one the pixel
# assertions encode (the harness builds that itself before running a scenario).
# Nothing is copied or generated: dwl.c still says `#include "config.h"`, and
# -iquote makes that resolve to configs/$(CONFIG)/config.h. A test run therefore
# cannot overwrite the config in use — the reason config.h no longer lives in
# dwl/. -iquote and not -I on purpose: wlroots' build directory ships a
# config.h of its own (meson's config.h) on the -I path, and a plain -I for
# ours would depend on the order of the include directories to beat it.
CONFIG     ?= user
CONFIG_DIR  = configs/$(CONFIG)

# flags for compiling
DWLCPPFLAGS = -I. -iquote $(CONFIG_DIR) -Itests/lib/control \
	-DWLR_USE_UNSTABLE -D_POSIX_C_SOURCE=200809L \
	-DVERSION=\"$(VERSION)\" $(XWAYLAND) $(CPPFLAGS)

# The control channel's transport is the fx-test library, vendored in tests/lib
# (tools/sync-harness-lib keeps the copy honest; tests/test_harness_pure.py runs
# its --check). It is compiled as its own object on purpose: dwl is a single
# translation unit and the library is not part of the window manager, it is
# linked against it. test-control.c, included at the end of dwl.c, registers
# dwl's commands with it.
TEST_LIB = tests/lib/control/control.o
DWLDEVCFLAGS = -g -Wpedantic -Wall -Wextra -Wdeclaration-after-statement \
	-Wno-unused-parameter -Wshadow -Wunused-macros -Werror=strict-prototypes \
	-Werror=implicit -Werror=return-type -Werror=incompatible-pointer-types \
	-Wfloat-conversion

# CFLAGS / LDFLAGS
PKGS      = wayland-server xkbcommon libinput pixman-1 $(XLIBS)
DWLCFLAGS = `$(PKG_CONFIG) --cflags $(PKGS)` $(WLR_INCS) $(DWLCPPFLAGS) $(DWLDEVCFLAGS) $(CFLAGS)
# `pkg-config --libs` names the -L directories of the libraries being linked.
# With wlroots built by --wrap-mode=forcefallback those point inside its build
# tree (pixman 0.46, wayland 1.26, xkbcommon 1.8), and the binary has to load
# those copies at runtime: a distro library with the same SONAME in /usr/lib is
# searched first otherwise. On ubuntu-24.04 the build then loads pixman 0.42,
# which has no pixman_region32_empty(), and dwl dies at startup with a loader
# error on libwlroots. Turn every -L into a -Wl,-rpath, so the binary runs from
# the tree it was linked against without an LD_LIBRARY_PATH around it.
PKG_LIBS  = $(shell $(PKG_CONFIG) --libs $(PKGS))
PKG_RPATHS = $(foreach d,$(patsubst -L%,%,$(filter -L%,$(PKG_LIBS))),-Wl,-rpath,$(d))
# A wlroots build with pinned fallbacks keeps those libraries inside its build
# tree; pkg-config may still name the distro copies, so search the fallback
# directories first when they exist.
FALLBACK_LIB_DIRS = $(wildcard \
	$(WLR_BUILD)/subprojects/wayland/src \
	$(WLR_BUILD)/subprojects/libxkbcommon \
	$(WLR_BUILD)/subprojects/pixman/pixman \
	$(WLR_BUILD)/subprojects/libdrm)
FALLBACK_LDFLAGS = $(foreach d,$(FALLBACK_LIB_DIRS),-L$(d) -Wl,-rpath,$(d))
LDLIBS    = $(PKG_LIBS) $(PKG_RPATHS) $(WLR_LIBS) -lm $(LIBS)

all: dwl

# Build the wlroots fork (subprojects/wlroots, a symlink to ../wlroots) that
# dwl links against. The build directory is the very one used when working on
# wlroots directly, so the two share their configuration and object files.
# MESON_SETUP_FLAGS is for the cases where the environment, not the tree,
# decides how the fork is configured: CI has to pass --wrap-mode=forcefallback
# because its distro is below wlroots' minimums and meson.build says nodownload.
MESON_SETUP_FLAGS ?=
$(WLR_BUILD)/build.ninja:
	meson setup $(WLR_BUILD) $(WLR_SUBPROJECT) -Dexamples=true -Dtests=true \
		$(MESON_SETUP_FLAGS)

wlroots: $(WLR_BUILD)/build.ninja
	ninja -C $(WLR_BUILD)

.PHONY: wlroots

# Switching CONFIG has to recompile, and the prerequisites cannot see it: both
# config headers are older than the binary. The stamp only changes when the
# name changes, so a normal `make` does not recompile.
CONFIG_STAMP = .config-stamp
$(CONFIG_STAMP): FORCE
	@printf '%s\n' '$(CONFIG)' | cmp -s - $@ || printf '%s\n' '$(CONFIG)' > $@
FORCE:

# Order-only: rebuilding wlroots must happen before linking, but must not by
# itself force dwl to be relinked.
dwl: $(CONFIG_STAMP) | wlroots
# The library is another project's source, built as it is at home (meson, no
# -Wdeclaration-after-statement): the warnings are not ours to fix here, and
# fixing them in the copy would break it away from fx-test.
$(TEST_LIB): tests/lib/control/control.c tests/lib/control/control.h \
	tests/lib/control/framing.h | wlroots
	$(CC) -c $< -o $@ $(DWLCFLAGS) -Wno-declaration-after-statement

dwl: dwl.c patches.c test-control.c client.h $(CONFIG_DIR)/config.h ime.h util.h config.mk \
	$(TEST_LIB) \
	wlr-layer-shell-unstable-v1-protocol.h \
	wlr-output-power-management-unstable-v1-protocol.h xdg-shell-protocol.h
	@if [ -f config.h ]; then \
		echo "error: dwl/config.h exists and shadows $(CONFIG_DIR)/config.h (a" >&2; \
		echo "       quoted #include searches the including file's directory first)." >&2; \
		echo "       Move it to configs/user/config.h: a stray copy there is how the" >&2; \
		echo "       file got lost once already." >&2; \
		exit 1; \
	fi
	$(CC) dwl.c $(TEST_LIB) $(DWLCFLAGS) $(LDFLAGS) $(FALLBACK_LDFLAGS) $(LDLIBS) -o $@

# wayland-scanner is a tool which generates C headers and rigging for Wayland
# protocols, which are specified in XML. wlroots requires you to rig these up
# to your build system yourself and provide them in the include path.
# The installed wayland-scanner.pc carries the path in `wayland_scanner`. With
# --wrap-mode=forcefallback the wayland subproject builds its own scanner and
# installs an *uninstalled* wayland-scanner.pc in wlroots' meson-uninstalled
# directory, which shadows the system package; meson drops `${bindir}` (and so
# the whole variable) from uninstalled files, and the answer is empty. A recipe
# would then run `client-header` as a command. So: the installed answer when it
# is a real file, else the scanner meson built inside the wlroots build, else
# whatever wayland-scanner resolves to on PATH.
WAYLAND_SCANNER_PC   = $(shell $(PKG_CONFIG) --variable=wayland_scanner wayland-scanner 2>/dev/null)
WAYLAND_SCANNER_WRAP = $(WLR_BUILD)/subprojects/wayland/src/wayland-scanner
WAYLAND_SCANNER      = $(shell \
	if [ -n "$(WAYLAND_SCANNER_PC)" ] && [ -x "$(WAYLAND_SCANNER_PC)" ]; then \
		printf '%s' "$(WAYLAND_SCANNER_PC)"; \
	elif [ -x "$(WAYLAND_SCANNER_WRAP)" ]; then \
		printf '%s' "$(WAYLAND_SCANNER_WRAP)"; \
	else \
		printf 'wayland-scanner'; \
	fi)
WAYLAND_PROTOCOLS = `$(PKG_CONFIG) --variable=pkgdatadir wayland-protocols`

# dwl generates the headers it includes: xdg-shell and
# wlr-output-power-management (the layers dwl binds itself), and layer-shell,
# because wlroots' `<wlr/types/wlr_layer_shell_v1.h>` includes the protocol
# header and does not install it. The layer-shell one is a server header
# because that is what wlroots' own build generates; upstream's `enum-header`
# variant was enough for its old includes but `enum-header` only exists from
# wayland-scanner 1.23 and Ubuntu 24.04 still ships 1.22.
#
# Upstream also generated `enum-header` copies of cursor-shape,
# pointer-constraints and ext-image-copy-capture. Nothing here includes them —
# the enums arrive through wlroots' own headers — so they are not generated.
wlr-layer-shell-unstable-v1-protocol.h:
	$(WAYLAND_SCANNER) server-header \
		protocols/wlr-layer-shell-unstable-v1.xml $@
wlr-output-power-management-unstable-v1-protocol.h:
	$(WAYLAND_SCANNER) server-header \
		protocols/wlr-output-power-management-unstable-v1.xml $@
xdg-shell-protocol.h:
	$(WAYLAND_SCANNER) server-header \
		$(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@

# The test client used by the harness (tools/test_window.c). It speaks
# xdg-shell + wl_shm, so it needs the *client* side of the protocol,
# which dwl (server) does not use.
XW_PKGS   = wayland-client
XW_CFLAGS = `$(PKG_CONFIG) --cflags $(XW_PKGS)` -I. $(DWLDEVCFLAGS) \
	-Wno-unused-parameter
XW_PKG_LIBS = $(shell $(PKG_CONFIG) --libs $(XW_PKGS))
XW_LIBS   = $(XW_PKG_LIBS) \
	$(foreach d,$(patsubst -L%,%,$(filter -L%,$(XW_PKG_LIBS))),-Wl,-rpath,$(d))

xdg-shell-client-protocol.h:
	$(WAYLAND_SCANNER) client-header \
		$(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@
xdg-shell-protocol.c:
	$(WAYLAND_SCANNER) private-code \
		$(WAYLAND_PROTOCOLS)/stable/xdg-shell/xdg-shell.xml $@

# layer-shell for the test client: private header + client header + code.
# In a separate directory (tools/proto), so it does not clash with the enum-only header
# at the root (used by dwl itself).
tools/proto/wlr-layer-shell-unstable-v1-protocol.h:
	mkdir -p tools/proto
	$(WAYLAND_SCANNER) server-header \
		protocols/wlr-layer-shell-unstable-v1.xml $@
tools/proto/wlr-layer-shell-unstable-v1-client-protocol.h: tools/proto/wlr-layer-shell-unstable-v1-protocol.h
	$(WAYLAND_SCANNER) client-header \
		protocols/wlr-layer-shell-unstable-v1.xml $@
tools/proto/wlr-layer-shell-unstable-v1-protocol.c: tools/proto/wlr-layer-shell-unstable-v1-protocol.h
	$(WAYLAND_SCANNER) private-code \
		protocols/wlr-layer-shell-unstable-v1.xml $@

tools/test_window: tools/test_window.c xdg-shell-client-protocol.h xdg-shell-protocol.c \
		tools/proto/wlr-layer-shell-unstable-v1-client-protocol.h \
		tools/proto/wlr-layer-shell-unstable-v1-protocol.c
	$(CC) tools/test_window.c xdg-shell-protocol.c \
		tools/proto/wlr-layer-shell-unstable-v1-protocol.c \
		$(XW_CFLAGS) -Itools/proto $(LDFLAGS) $(XW_LIBS) -o $@

test-tools: tools/test_window
.PHONY: test-tools

clean:
	rm -f dwl tools/test_window *.o *-protocol.h $(CONFIG_STAMP) $(TEST_LIB)

dist: clean
	mkdir -p dwl-$(VERSION)
	cp -R LICENSE* Makefile CHANGELOG.md README.md client.h config.def.h \
		config.mk configs protocols dwl.1 dwl.c ime.h util.h dwl.desktop \
		dwl-$(VERSION)
	tar -caf dwl-$(VERSION).tar.gz dwl-$(VERSION)
	rm -rf dwl-$(VERSION)

install: dwl
	mkdir -p $(DESTDIR)$(PREFIX)/bin
	rm -f $(DESTDIR)$(PREFIX)/bin/dwl
	cp -f dwl $(DESTDIR)$(PREFIX)/bin
	chmod 755 $(DESTDIR)$(PREFIX)/bin/dwl
	mkdir -p $(DESTDIR)$(MANDIR)/man1
	cp -f dwl.1 $(DESTDIR)$(MANDIR)/man1
	chmod 644 $(DESTDIR)$(MANDIR)/man1/dwl.1
	mkdir -p $(DESTDIR)$(DATADIR)/wayland-sessions
	cp -f dwl.desktop $(DESTDIR)$(DATADIR)/wayland-sessions/dwl.desktop
	chmod 644 $(DESTDIR)$(DATADIR)/wayland-sessions/dwl.desktop
uninstall:
	rm -f $(DESTDIR)$(PREFIX)/bin/dwl $(DESTDIR)$(MANDIR)/man1/dwl.1 \
		$(DESTDIR)$(DATADIR)/wayland-sessions/dwl.desktop
