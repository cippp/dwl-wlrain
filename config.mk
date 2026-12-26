_VERSION = 0.9-dev
VERSION  = `git describe --tags --dirty 2>/dev/null || echo $(_VERSION)`

PKG_CONFIG = pkg-config

# paths
PREFIX = /usr/local
MANDIR = $(PREFIX)/share/man
DATADIR = $(PREFIX)/share

# wlroots is taken from the fork in subprojects/wlroots, which is a symlink to
# the ../wlroots checkout. It is built from source (see the Makefile), so use
# the uninstalled pkg-config file meson generates in its build directory.
WLR_SUBPROJECT = subprojects/wlroots
WLR_BUILD      = $(WLR_SUBPROJECT)/build

export PKG_CONFIG_PATH := $(abspath $(WLR_BUILD)/meson-uninstalled):$(PKG_CONFIG_PATH)

WLR_INCS = `$(PKG_CONFIG) --cflags wlrain-0.21`
# The library is never installed: rpath so the loader finds it in the build dir.
WLR_LIBS = `$(PKG_CONFIG) --libs wlrain-0.21` -Wl,-rpath,$(abspath $(WLR_BUILD))

# Allow using an alternative wlroots installation
# This has to have all the includes required by wlroots, e.g:
# Assuming wlroots git repo is "${PWD}/wlroots" and you only ran "meson setup build && ninja -C build"
#WLR_INCS = -I/usr/include/pixman-1 -I/usr/include/elogind -I/usr/include/libdrm \
#	-I$(PWD)/wlroots/include
# Set -rpath to avoid using the wrong library.
#WLR_LIBS = -Wl,-rpath,$(PWD)/wlroots/build -L$(PWD)/wlroots/build -lwlroots-0.20

# Assuming you ran "meson setup --prefix ${PWD}/0.20 build && ninja -C build install"
#WLR_INCS = -I/usr/include/pixman-1 -I/usr/include/elogind -I/usr/include/libdrm \
#	-I$(PWD)/wlroots/0.20/include/wlroots-0.20
#WLR_LIBS = -Wl,-rpath,$(PWD)/wlroots/0.20/lib64 -L$(PWD)/wlroots/0.20/lib64 -lwlroots-0.20

XWAYLAND = -DXWAYLAND
XLIBS = xcb xcb-icccm
# Uncomment to build XWayland support
#XWAYLAND = -DXWAYLAND
#XLIBS = xcb xcb-icccm

# dwl itself only uses C99 features, but wlroots' headers use anonymous unions (C11).
# To avoid warnings about them, we do not use -std=c99 and instead of using the
# gmake default 'CC=c99', we use cc.
CC = cc
