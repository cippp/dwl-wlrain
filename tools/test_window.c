/*
 * test_window — minimal Wayland client for the test harness.
 *
 * Draws a single-color surface (no text, no fonts, no
 * default animations), so pixel assertions are deterministic and
 * independent of a terminal like foot.
 *
 *   test_window [--color RRGGBB[AA]] [--toggle RRGGBB[AA]]
 *               [--size WxH] [--app-id ID] [--title TITLE] [--subsurface]
 *               [--layer-shell [--anchor EDGE] [--margin N] [--layer L]]
 *               [--popup [--popup-outside] [--submenu RRGGBB[AA]]
 *                [--popup-toggle]]
 *               [--opaque-region]
 *
 * `--anchor` / `--margin` / `--layer` give the layer-shell panel position:
 * `--anchor top-right --margin 24 --layer overlay` is a notification like dunst,
 * `--anchor top-left` (default, with `--layer top`) is a panel like fuzzel.
 * The output edge cancels the radius of that corner (see
 * `layer_corner_radii()`), so a panel stuck to the edges has square corners.
 *
 * `--popup-outside` places the popup below the parent (not over it), so the
 * wallpaper behind it (blur) is visible and a parent close to the bottom edge
 * forces the unconstrain into the screen.
 *
 * `--submenu` creates a second popup, child of the first (menu with submenu),
 * attached to its right edge and aligned to the top; it has the color given here.
 *
 * `--toggle` is the color it switches to on SIGUSR1 (the `signal_client` command from
 * the control channel), then it alternates on each signal: this is how damage
 * after a buffer change is tested without depending on time.
 *
 * `--popup-toggle` makes SIGUSR1 show/hide the popup instead of changing the
 * color: a menu opening and closing over a blurred window, with no client
 * teardown in between.
 *
 * `--opaque-region` declares the surface's opaque region as the whole buffer (like
 * Firefox): the buffer stays ARGB (so `buffer_is_opaque` is false), but
 * the compositor believes nothing under the client is visible. With rounded corners,
 * the clipped corner then remains without a background underneath, if the scene does not remove
 * the corners from the client's opaque region.
 *
 * `--subsurface` draws the content in a subsurface (the main
 * surface stays empty), like Firefox: this is the case where the buffer that reaches
 * the client's corner is NOT the surface's main buffer, and corner
 * rounding is applied incorrectly. It reproduces the bug without starting Firefox.
 *
 * Colors are premultiplied ARGB8888. `RRGGBB` means opaque; for
 * transparency (blur visible behind) use `RRGGBBAA`, e.g. `10101080`.
 *
 * Only wl_shm is used: no EGL, no drm — it runs identically on llvmpipe
 * and on the GPU.
 */

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <wayland-client.h>

#include "xdg-shell-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct zwlr_layer_shell_v1 *layer_shell;
static struct wl_shm *shm;
static struct wl_subcompositor *subcompositor;
static struct xdg_wm_base *wm_base;
static struct wl_surface *surface;
static struct xdg_surface *xdg_surface;
static struct xdg_toplevel *toplevel;
/* the subsurface in which we draw, when --subsurface is given */
static struct wl_surface *sub_surface;
static struct wl_subsurface *wl_subsurface;

static int width = 320, height = 200;
static int pending_width, pending_height;
static uint32_t color = 0x101010ff;
static uint32_t toggle_color = 0;
static bool toggled;
static bool use_subsurface;
static bool use_popup;
/* the popup (like dunst): separate surface, anchored over the toplevel */
static struct wl_surface *pop_surface;
static bool popup_configured;
static int popup_w, popup_h;
static bool xdg_surface_configured;
static struct xdg_surface *pop_xdg;
static struct xdg_popup *pop_obj;
/* the submenu: popup child of the popup, like a level 2 menu */
static struct wl_surface *sub_surface;
static struct xdg_surface *sub_xdg;
static struct xdg_popup *sub_obj;
static uint32_t submenu_color = 0xff00ff;
static bool use_submenu;
static bool submenu_xdg_configured;
static bool submenu_configured;
static int submenu_w, submenu_h;
static bool use_layer_shell;
static bool use_opaque_region;
static bool popup_outside;
static bool popup_toggle;
/* the layer-shell panel position: default like a panel (fuzzel) */
static uint32_t layer = ZWLR_LAYER_SHELL_V1_LAYER_TOP;
static uint32_t anchor = ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
		| ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
static int margin;
static int sig_pipe[2] = {-1, -1};

static void
die(const char *msg)
{
	fprintf(stderr, "test_window: %s\n", msg);
	exit(1);
}

static uint32_t
parse_color(const char *str)
{
	size_t len = strlen(str);
	uint32_t v = 0;

	if (str[0] == '#') {
		str++;
		len--;
	}
	if (len != 6 && len != 8) {
		die("invalid color (expected RRGGBB or RRGGBBAA)");
	}
	if (sscanf(str, "%x", &v) != 1) {
		die("invalid color");
	}
	if (len == 6) {
		/* RRGGBB -> RRGGBBff */
		v = (v << 8) | 0xff;
	}
	/* 0xRRGGBBAA — the byte order is kept in the number, so `10101080` reads
	 * as red 0x10, green 0x10, blue 0x10, alpha 0x80. premultiply() is what
	 * turns it into the word the compositor's buffers expect. */
	return v;
}

/* Premultiplied ARGB8888, as wl_shm expects it. The input is `0xRRGGBBAA`
 * (parse_color) and the result is `0xAARRGGBB`, which little-endian memory
 * writes as B,G,R,A — exactly DRM_FORMAT_ARGB8888. */
static uint32_t
premultiply(uint32_t rgba)
{
	uint32_t a = rgba & 0xff;
	uint32_t r = (rgba >> 24) & 0xff, g = (rgba >> 16) & 0xff, b = (rgba >> 8) & 0xff;

	r = r * a / 255;
	g = g * a / 255;
	b = b * a / 255;
	return (a << 24) | (r << 16) | (g << 8) | b;
}

static int
create_shm_file(size_t size)
{
	int fd = memfd_create("test-window", MFD_CLOEXEC);

	if (fd >= 0) {
		if (ftruncate(fd, (off_t)size) == 0) {
			return fd;
		}
		close(fd);
		die("ftruncate on memfd failed");
	}

	/* fallback: anonymous temporary file. shm_open does not replace any
	 * "template" (that is what mkstemp does), so we build the name ourselves, with the PID and
	 * the current attempt: otherwise all retries hit the same name. */
	{
		int tries;

		for (tries = 0; tries < 32; tries++) {
			char name[64];
			int tmp;

			snprintf(name, sizeof(name), "/test-window-%d-%d",
				(int)getpid(), tries);
			tmp = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
			if (tmp < 0) {
				if (errno != EEXIST) {
					die("shm_open failed");
				}
				continue;
			}
			shm_unlink(name);
			if (ftruncate(tmp, (off_t)size) < 0) {
				close(tmp);
				die("ftruncate failed");
			}
			return tmp;
		}
	}
	die("cannot create the shm buffer");
	return -1;
}

static void
buffer_release(void *data, struct wl_buffer *buffer)
{
	wl_buffer_destroy(buffer);
}

static const struct wl_buffer_listener buffer_listener = {
	.release = buffer_release,
};

/* the surface in which we draw: the main one, or the subsurface when
 * --subsurface is given (like Firefox) */
static struct wl_surface *
draw_surface(void)
{
	return use_subsurface ? sub_surface : surface;
}

/* single-color shm buffer, WxH */
static struct wl_buffer *
create_buffer(uint32_t pixel, int w, int h)
{
	struct wl_shm_pool *pool;
	struct wl_buffer *buffer;
	int stride = w * 4;
	size_t size = (size_t)stride * h;
	uint32_t *data;
	int fd = create_shm_file(size);

	data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (data == MAP_FAILED) {
		close(fd);
		die("mmap failed");
	}
	for (size_t i = 0; i < size / 4; i++) {
		data[i] = pixel;
	}
	munmap(data, size);

	pool = wl_shm_create_pool(shm, fd, (int32_t)size);
	buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride,
		WL_SHM_FORMAT_ARGB8888);
	wl_buffer_add_listener(buffer, &buffer_listener, NULL);
	wl_shm_pool_destroy(pool);
	close(fd);
	return buffer;
}

static void
set_opaque_region(struct wl_surface *surf, int w, int h)
{
	struct wl_region *region;

	if (!use_opaque_region) {
		return;
	}
	region = wl_compositor_create_region(compositor);
	wl_region_add(region, 0, 0, w, h);
	wl_surface_set_opaque_region(surf, region);
	wl_region_destroy(region);
}

static void create_popup(void);
static void create_submenu(void);
static void maybe_draw_submenu(void);

static uint32_t
parse_anchor(const char *s)
{
	if (strcmp(s, "top-left") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
			| ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
	if (strcmp(s, "top-right") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP
			| ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
	if (strcmp(s, "bottom-left") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
			| ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
	if (strcmp(s, "bottom-right") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM
			| ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
	if (strcmp(s, "top") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
	if (strcmp(s, "bottom") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;
	if (strcmp(s, "left") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
	if (strcmp(s, "right") == 0)
		return ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
	die("--anchor expects top-left|top-right|bottom-left|bottom-right|top|bottom|left|right");
	return 0;
}

static uint32_t
parse_layer(const char *s)
{
	if (strcmp(s, "background") == 0)
		return ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
	if (strcmp(s, "bottom") == 0)
		return ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM;
	if (strcmp(s, "top") == 0)
		return ZWLR_LAYER_SHELL_V1_LAYER_TOP;
	if (strcmp(s, "overlay") == 0)
		return ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
	die("--layer expects background|bottom|top|overlay");
	return 0;
}

static void
draw(void)
{
	/* wl_shm ARGB8888 = DRM_FORMAT_ARGB8888: the word 0xAARRGGBB, written
	 * directly (little-endian ⇒ in memory B,G,R,A) */
	/* the popup (--toggle) has its own color, so the scenario can distinguish it
	 * from the parent window */
	uint32_t pixel = premultiply(toggled ? toggle_color : color);
	struct wl_buffer *buffer = create_buffer(pixel, width, height);
	/* the parent (toplevel) is always draw_surface(); the popup (red) is
	 * rendered in popup_configure, after dwl sends configure. */
	struct wl_surface *target = draw_surface();

	wl_surface_attach(target, buffer, 0, 0);
	wl_surface_damage_buffer(target, 0, 0, width, height);
	set_opaque_region(target, width, height);
	if (use_subsurface) {
		/* like Firefox: the main surface also has a buffer (the window
		 * background), and the content is in the subsurface. Without a buffer on
		 * the main surface, wl_surface.mapped stays false and
		 * the compositor does not map the client at all. */
		struct wl_buffer *main_buffer = create_buffer(pixel, width, height);
		wl_surface_attach(surface, main_buffer, 0, 0);
		wl_surface_damage_buffer(surface, 0, 0, width, height);
		set_opaque_region(surface, width, height);
		/* the order required by the protocol: the subsurface is committed
		 * first, synchronously, then the main surface attaches it */
		wl_subsurface_set_sync(wl_subsurface);
		wl_surface_commit(sub_surface);
		wl_surface_commit(surface);
		return;
	}
	if (pop_surface) {
		/* the parent (toplevel) is already attached (the line above); we commit
		 * only. The popup (red) is attached only after both configures
		 * (xdg_surface + xdg_popup) have arrived. */
		wl_surface_commit(draw_surface());
		if (xdg_surface_configured && popup_configured) {
			struct wl_buffer *pbuffer =
				create_buffer(premultiply(toggle_color), popup_w, popup_h);
			wl_surface_attach(pop_surface, pbuffer, 0, 0);
			wl_surface_damage_buffer(pop_surface, 0, 0, popup_w, popup_h);
			set_opaque_region(pop_surface, popup_w, popup_h);
			wl_surface_commit(pop_surface);
			/* the popup is mapped: only now can it receive a child */
			create_submenu();
		}
		return;
	}
	wl_surface_commit(surface);
	/* the popup is created only after the parent has a buffer (is mapped):
	 * the protocol requires the parent surface to be mapped */
	create_popup();
}

/* --- protocols ---------------------------------------------------------- */

static void
wm_base_ping(void *data, struct xdg_wm_base *wm, uint32_t serial)
{
	xdg_wm_base_pong(wm, serial);
}

static const struct xdg_wm_base_listener wm_base_listener = {
	.ping = wm_base_ping,
};

static void
xdg_surface_configure(void *data, struct xdg_surface *surf, uint32_t serial)
{
	xdg_surface_ack_configure(surf, serial);
	if (pending_width > 0 && pending_height > 0) {
		width = pending_width;
		height = pending_height;
	}
	draw();
}

static const struct xdg_surface_listener xdg_surface_listener = {
	.configure = xdg_surface_configure,
};

/* --- layer shell (like fuzzel) ------------------------------------------- */

static void
layer_configure(void *data, struct zwlr_layer_surface_v1 *l,
		uint32_t serial, uint32_t w, uint32_t h)
{
	/* the compositor configures the surface before the first buffer */
	zwlr_layer_surface_v1_ack_configure(l, serial);
	if (w > 0 && h > 0) {
		width = (int)w;
		height = (int)h;
	}
	draw();
}

static void
layer_closed(void *data, struct zwlr_layer_surface_v1 *l)
{
	exit(0);
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
	.configure = layer_configure,
	.closed = layer_closed,
};

/* --- popup (like dunst) -------------------------------------------------- */

static void
pop_xdg_configure(void *data, struct xdg_surface *surf, uint32_t serial)
{
	xdg_surface_ack_configure(surf, serial);
	xdg_surface_configured = true;
	draw();
}

static const struct xdg_surface_listener pop_xdg_listener = {
	.configure = pop_xdg_configure,
};

static void
popup_configure(void *data, struct xdg_popup *popup,
		int32_t x, int32_t y, int32_t w, int32_t h)
{
	/* xdg_popup has no ack request: the popup's xdg_surface is acked
	 * (pop_xdg_configure) */
	if (w > 0 && h > 0) {
		popup_w = w;
		popup_h = h;
	}
	popup_configured = true;
}

/* the submenu buffer is attached only after the ack (as with the popup): the
 * xdg_popup configure provides the size, the xdg_surface ack allows the commit */
static void
maybe_draw_submenu(void)
{
	struct wl_buffer *buffer;

	if (!sub_surface || !submenu_xdg_configured || !submenu_configured)
		return;
	/* each ack re-attaches the buffer: a later unconstrain may change
	 * the requested size */
	buffer = create_buffer(premultiply(submenu_color), submenu_w, submenu_h);
	wl_surface_attach(sub_surface, buffer, 0, 0);
	wl_surface_damage_buffer(sub_surface, 0, 0, submenu_w, submenu_h);
	set_opaque_region(sub_surface, submenu_w, submenu_h);
	wl_surface_commit(sub_surface);
}

static const struct xdg_popup_listener popup_listener = {
	.configure = popup_configure,
	.popup_done = NULL,
};

/* creates the popup (like dunst): anchored bottom-left in the toplevel */
static void
create_popup(void)
{
	struct xdg_positioner *pos;

	if (!use_popup || pop_obj || !xdg_surface) {
		return;
	}
	pos = xdg_wm_base_create_positioner(wm_base);
	if (popup_outside) {
		/* below the parent, aligned to its left: the wallpaper is visible behind
		 * (the popup blur), and a parent close to the bottom edge
		 * pushes the popup off-screen — unconstrain */
		xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_BOTTOM_LEFT);
	} else {
		xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP_LEFT);
	}
	xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
	/* Like GTK/Qt: without this, a popup requested off-screen stays there,
	 * because unconstrain respects the client's constraint_adjustment.
	 * With them, the menu flips (FLIP_Y) or slides (SLIDE_X) into the screen. */
	xdg_positioner_set_constraint_adjustment(pos,
			XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_FLIP_Y
			| XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X);
	xdg_positioner_set_size(pos, width, height);
	/* The protocol requires a positioner to have BOTH a non-zero size AND a non-zero
	 * anchor rectangle (xdg_positioner: "must have a non-zero size set by set_size,
	 * and a non-zero anchor rectangle set by set_anchor_rect"). Without this
	 * line, wlroots correctly responds with invalid_positioner. */
	xdg_positioner_set_anchor_rect(pos, 0, 0, width, height);
	pop_surface = wl_compositor_create_surface(compositor);
	pop_xdg = xdg_wm_base_get_xdg_surface(wm_base, pop_surface);
	xdg_surface_add_listener(pop_xdg, &pop_xdg_listener, NULL);
	pop_obj = xdg_surface_get_popup(pop_xdg, xdg_surface, pos);
	xdg_popup_add_listener(pop_obj, &popup_listener, NULL);
	wl_surface_set_buffer_scale(pop_surface, 1);
	wl_surface_set_buffer_transform(pop_surface, WL_OUTPUT_TRANSFORM_NORMAL);
	xdg_positioner_destroy(pos);
	/* the first commit of the popup surface (without a buffer) triggers
	 * dwl to compute the geometry (commitpopup → unconstrain_from_box)
	 * and send xdg_popup.configure; the buffer is attached afterwards */
	wl_surface_commit(pop_surface);
	draw();
}

/* --- submenu (menu with submenu) ----------------------------------------- */

static void
sub_xdg_configure(void *data, struct xdg_surface *surf, uint32_t serial)
{
	xdg_surface_ack_configure(surf, serial);
	submenu_xdg_configured = true;
	maybe_draw_submenu();
}

static const struct xdg_surface_listener sub_xdg_listener = {
	.configure = sub_xdg_configure,
};

static void
submenu_configure(void *data, struct xdg_popup *popup,
		int32_t x, int32_t y, int32_t w, int32_t h)
{
	if (w > 0 && h > 0) {
		submenu_w = w;
		submenu_h = h;
	}
	submenu_configured = true;
	maybe_draw_submenu();
}

static const struct xdg_popup_listener submenu_listener = {
	.configure = submenu_configure,
	.popup_done = NULL,
};

/* a level 2, like a menu's submenu: anchored top-right in the popup, with
 * bottom-right gravity, so it appears attached to its right edge */
static void
create_submenu(void)
{
	struct xdg_positioner *pos;

	if (!use_submenu || sub_obj || !pop_obj || !popup_configured)
		return;
	pos = xdg_wm_base_create_positioner(wm_base);
	xdg_positioner_set_anchor(pos, XDG_POSITIONER_ANCHOR_TOP_RIGHT);
	xdg_positioner_set_gravity(pos, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
	xdg_positioner_set_anchor_rect(pos, 0, 0, popup_w, popup_h);
	submenu_w = popup_w / 2;
	submenu_h = popup_h / 2;
	xdg_positioner_set_size(pos, submenu_w, submenu_h);
	sub_surface = wl_compositor_create_surface(compositor);
	sub_xdg = xdg_wm_base_get_xdg_surface(wm_base, sub_surface);
	xdg_surface_add_listener(sub_xdg, &sub_xdg_listener, NULL);
	/* the parent is the popup's xdg_surface: the protocol allows a popup
	 * child of another popup, but not of a layer-shell surface */
	sub_obj = xdg_surface_get_popup(sub_xdg, pop_xdg, pos);
	xdg_popup_add_listener(sub_obj, &submenu_listener, NULL);
	wl_surface_set_buffer_scale(sub_surface, 1);
	wl_surface_set_buffer_transform(sub_surface, WL_OUTPUT_TRANSFORM_NORMAL);
	xdg_positioner_destroy(pos);
	wl_surface_commit(sub_surface);
}

static void
toplevel_configure(void *data, struct xdg_toplevel *tl,
		int32_t w, int32_t h, struct wl_array *states)
{
	pending_width = w;
	pending_height = h;
}

static void
toplevel_close(void *data, struct xdg_toplevel *tl)
{
	/* closing is controlled by the compositor (kill_client) */
	exit(0);
}

static const struct xdg_toplevel_listener toplevel_listener = {
	.configure = toplevel_configure,
	.close = toplevel_close,
};

static void
registry_global(void *data, struct wl_registry *registry, uint32_t name,
		const char *interface, uint32_t version)
{
	if (strcmp(interface, wl_compositor_interface.name) == 0) {
		compositor = wl_registry_bind(registry, name,
			&wl_compositor_interface, 4);
	} else if (strcmp(interface, wl_shm_interface.name) == 0) {
		shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
	} else if (strcmp(interface, zwlr_layer_shell_v1_interface.name) == 0) {
		layer_shell = wl_registry_bind(registry, name,
			&zwlr_layer_shell_v1_interface, 4);
	} else if (strcmp(interface, wl_subcompositor_interface.name) == 0) {
		subcompositor = wl_registry_bind(registry, name,
			&wl_subcompositor_interface, 1);
	} else if (strcmp(interface, xdg_wm_base_interface.name) == 0) {
		wm_base = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm_base, &wm_base_listener, NULL);
	}
}

static void
registry_global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

/* --- the buffer change signal ------------------------------------------- */

/* hides the popup: the compositor sees the surface disappear and damages its
 * former area, which is what a menu closing does */
static void
destroy_popup(void)
{
	if (!pop_obj) {
		return;
	}
	/* a child popup goes with its parent */
	if (sub_obj) {
		xdg_popup_destroy(sub_obj);
		sub_obj = NULL;
	}
	if (sub_surface) {
		xdg_surface_destroy(sub_xdg);
		wl_surface_destroy(sub_surface);
		sub_xdg = NULL;
		sub_surface = NULL;
		submenu_configured = false;
		submenu_xdg_configured = false;
	}
	xdg_popup_destroy(pop_obj);
	pop_obj = NULL;
	xdg_surface_destroy(pop_xdg);
	wl_surface_destroy(pop_surface);
	pop_xdg = NULL;
	pop_surface = NULL;
	popup_configured = false;
	xdg_surface_configured = false;
}

static void
handle_signal(void)
{
	char buf[16];

	while (read(sig_pipe[0], buf, sizeof(buf)) > 0) {
	}
	if (popup_toggle) {
		/* no draw() here: it recreates the popup at the end */
		if (pop_obj) {
			destroy_popup();
		} else {
			create_popup();
		}
		return;
	}
	toggled = !toggled;
	draw();
}

static void
signal_handler(int signo)
{
	char c = 1;
	ssize_t ignored = write(sig_pipe[1], &c, 1);

	(void)ignored;
	(void)signo;
}

int
main(int argc, char *argv[])
{
	struct wl_registry *registry;
	struct zwlr_layer_surface_v1 *ls;
	const char *title = "test_window";
	const char *app_id = "test_window";
	struct sigaction sa = {0};
	int i;

	for (i = 1; i < argc; i++) {
		/* `--subsurface` is a flag (no value): we check it before
		 * the general argument requirement */
		if (strcmp(argv[i], "--subsurface") == 0) {
			use_subsurface = true;
			continue;
		}
		if (strcmp(argv[i], "--layer-shell") == 0) {
			use_layer_shell = true;
			continue;
		}
		if (strcmp(argv[i], "--popup") == 0) {
			use_popup = true;
			continue;
		}
		if (strcmp(argv[i], "--popup-toggle") == 0) {
			/* implies --popup */
			use_popup = true;
			popup_toggle = true;
			continue;
		}
		if (strcmp(argv[i], "--opaque-region") == 0) {
			use_opaque_region = true;
			continue;
		}
		if (strcmp(argv[i], "--popup-outside") == 0) {
			popup_outside = true;
			continue;
		}
		if (i + 1 >= argc) {
			die("missing argument after option");
		}
		if (strcmp(argv[i], "--color") == 0) {
			color = parse_color(argv[++i]);
		} else if (strcmp(argv[i], "--toggle") == 0) {
			toggle_color = parse_color(argv[++i]);
		} else if (strcmp(argv[i], "--size") == 0) {
			if (sscanf(argv[++i], "%dx%d", &width, &height) != 2 ||
					width <= 0 || height <= 0) {
				die("--size expects WxH");
			}
		} else if (strcmp(argv[i], "--title") == 0) {
			title = argv[++i];
		} else if (strcmp(argv[i], "--app-id") == 0) {
			app_id = argv[++i];
		} else if (strcmp(argv[i], "--anchor") == 0) {
			anchor = parse_anchor(argv[++i]);
		} else if (strcmp(argv[i], "--margin") == 0) {
			margin = atoi(argv[++i]);
			if (margin < 0) {
				die("--margin expects a non-negative number");
			}
		} else if (strcmp(argv[i], "--layer") == 0) {
			layer = parse_layer(argv[++i]);
		} else if (strcmp(argv[i], "--submenu") == 0) {
			submenu_color = parse_color(argv[++i]);
			use_submenu = true;
		} else {
			die("unknown option");
		}
	}

	if (pipe2(sig_pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
		die("pipe2 failed");
	}
	sa.sa_handler = signal_handler;
	sa.sa_flags = SA_RESTART;
	sigaction(SIGUSR1, &sa, NULL);

	display = wl_display_connect(NULL);
	if (!display) {
		die("cannot open the Wayland connection (WAYLAND_DISPLAY?)");
	}
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	wl_display_roundtrip(display);
	if (!compositor || !shm || !wm_base) {
		die("missing wl_compositor/wl_shm/xdg_wm_base");
	}
	if (use_subsurface && !subcompositor) {
		die("missing wl_subcompositor (--subsurface)");
	}

	surface = wl_compositor_create_surface(compositor);
	if (use_layer_shell) {
		/* layer-shell client, like fuzzel: panel anchored on the edges, without
		 * an exclusive zone (it does not move the tiling) */
		if (!layer_shell) {
			die("missing zwlr_layer_shell_v1 (--layer-shell)");
		}
		ls = zwlr_layer_shell_v1_get_layer_surface(layer_shell, surface, NULL,
			layer, "test_window");
		zwlr_layer_surface_v1_set_size(ls, width, height);
		/* default top-left (like fuzzel): anchoring on all sides would
		 * contradict the size, and the compositor would reconfigure in a loop */
		zwlr_layer_surface_v1_set_anchor(ls, anchor);
		zwlr_layer_surface_v1_set_margin(ls, margin, margin, margin, margin);
		zwlr_layer_surface_v1_set_exclusive_zone(ls, -1);
		zwlr_layer_surface_v1_set_keyboard_interactivity(ls,
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
		zwlr_layer_surface_v1_add_listener(ls, &layer_listener, NULL);
		/* first commit without a buffer: the compositor configures the surface
		 * (the protocol requires configure before the first buffer) */
		wl_surface_commit(surface);
		goto event_loop;
	}
	xdg_surface = xdg_wm_base_get_xdg_surface(wm_base, surface);
	xdg_surface_add_listener(xdg_surface, &xdg_surface_listener, NULL);
	toplevel = xdg_surface_get_toplevel(xdg_surface);
	xdg_toplevel_add_listener(toplevel, &toplevel_listener, NULL);
	xdg_toplevel_set_title(toplevel, title);
	xdg_toplevel_set_app_id(toplevel, app_id);

	/* the subsurface (like Firefox): the content is in it, the main surface
	 * stays empty. The buffer that reaches the client's corner is then not
	 * the main surface's buffer — the case that produces the "clipped corner
	 * without border". */
	if (use_subsurface) {
		sub_surface = wl_compositor_create_surface(compositor);
		wl_surface_set_buffer_scale(sub_surface, 1);
		wl_surface_set_buffer_transform(sub_surface, WL_OUTPUT_TRANSFORM_NORMAL);
		wl_subsurface = wl_subcompositor_get_subsurface(subcompositor,
			sub_surface, surface);
		wl_subsurface_set_position(wl_subsurface, 0, 0);
	}

	/* no buffer in the first commit: we receive configure from the compositor and
	 * draw only after the ack (dwl gives us the tiling geometry) */
	wl_surface_commit(surface);

event_loop:
	/* poll on both fds: Wayland events and SIGUSR1 (self-pipe) */
	for (;;) {
		struct pollfd fds[2];
		int ret;

		if (wl_display_prepare_read(display) != 0) {
			if (wl_display_dispatch_pending(display) < 0) {
				break;
			}
			wl_display_flush(display);
			continue;
		}
		wl_display_flush(display);
		fds[0].fd = wl_display_get_fd(display);
		fds[0].events = POLLIN;
		fds[1].fd = sig_pipe[0];
		fds[1].events = POLLIN;
		ret = poll(fds, 2, -1);
		if (ret < 0) {
			wl_display_cancel_read(display);
			if (errno == EINTR) {
				continue;
			}
			break;
		}
		if (fds[0].revents & POLLIN) {
			if (wl_display_read_events(display) < 0) {
				break;
			}
		} else {
			wl_display_cancel_read(display);
		}
		if (fds[1].revents & POLLIN) {
			handle_signal();
		}
		if (wl_display_dispatch_pending(display) < 0) {
			break;
		}
	}

	return 0;
}
