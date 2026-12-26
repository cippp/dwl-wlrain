/*
 * Control channel for automated testing (headless and nested).
 *
 * It is enabled ONLY with DWL_TEST_CONTROL=1 in the environment; never by default.
 * Protocol: text, one command per line, response with ACK per line:
 *
 *   > set_wallpaper /path/img.png
 *   < OK set_wallpaper
 *   < ERR <message>
 *
 * Each command is executed on the compositor thread (event loop), so
 * no arbitrary sleeps are needed in the harness: the ACK means that
 * the command was applied. To wait for a real frame, the harness
 * uses `settle`, which waits for a confirmed frame commit.
 *
 * The transport (the socket, the framing, the reply buffer) is fx-test's
 * library, vendored in tests/lib/control and linked with dwl; what is here is
 * the commands. The file itself is textually included in dwl.c (a single TU), so
 * the handlers can read the window manager's state directly.
 */

#include <errno.h>
#include <inttypes.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <drm_fourcc.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/backend/multi.h>
#include <wlr/render/allocator.h>
#include <wlr/render/interface.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

/* The channel's transport: the fx-test library, vendored in tests/lib/control
 * (tools/sync-harness-lib). This file registers dwl's commands with it and says
 * what they answer; the socket, the framing and the reply buffer are the
 * library's, and it is not included textually: it is compiled as its own
 * object, which is the point of it being a library. */
#include "control.h"
/* The one thing both ends of the channel have to agree on, and so the one thing
 * a command handler can ask: how many arguments a line may have. */
#include "framing.h"

static void test_control_init(struct wl_display *control_dpy);

#define TEST_CONTROL_SOCK "/tmp/dwl-test-control.sock"

/* clients started via spawn_client, so the harness can kill them */
#define TEST_MAX_CLIENTS 32
struct TestClient {
	pid_t pid; /* process group leader (the child does setsid) */
	int id;    /* the compositor id, filled in on creation; 0 = not yet applied */
};
static struct TestClient test_clients[TEST_MAX_CLIENTS];
static int test_client_count;

/* Only one spawn is in flight at a time: the child's process group is compared with
 * the new client's, to find its compositor id (the child starts
 * via `sh -c`, so its pid is not the command's pid). */
static bool test_spawn_pending;
static pid_t test_spawn_pgid;
static int test_spawn_slot = -1;

static struct wl_display *test_dpy;
static struct control *test_control;

/* The commands below were written against the shared reply buffer; it is the
 * library's now, and the library flushes it once the line has been handled.
 * These three names stay, so a command reads the same as before. */
#define test_replyf(...) control_reply(test_control, __VA_ARGS__)

static void
test_reply_ok(const char *cmd)
{
	control_reply_ok(test_control, cmd);
}

static void
test_reply_err(const char *cmd, const char *fmt, ...)
{
	char msg[1024];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(msg, sizeof(msg), fmt, ap);
	va_end(ap);
	control_reply_err(test_control, cmd, "%s", msg);
}

static void
test_flush_reply(void)
{
	control_reply_send(test_control);
}

/* --- renderer identity -------------------------------------------------- */

/* The DRM node behind the renderer's fd. Reading /proc/self/fd would give the
 * path the fd was opened with, which may be a by-path symlink; the character
 * device in sysfs resolves to the node itself. */
static bool
test_drm_node_from_fd(int fd, char *node, size_t len)
{
	struct stat st;
	char sysfs[64], target[512];
	const char *base;
	ssize_t n;

	if (fstat(fd, &st) < 0 || !S_ISCHR(st.st_mode)) {
		return false;
	}
	snprintf(sysfs, sizeof(sysfs), "/sys/dev/char/%u:%u",
		(unsigned)major(st.st_rdev), (unsigned)minor(st.st_rdev));
	n = readlink(sysfs, target, sizeof(target) - 1);
	if (n < 0 || n >= (ssize_t)sizeof(target) - 1) {
		return false;
	}
	target[n] = '\0';
	base = strrchr(target, '/');
	if (!base || !base[1] || strlen(base + 1) >= len) {
		return false;
	}
	snprintf(node, len, "%s", base + 1);
	return true;
}

/* One `KEY=value` line from the DRM device's uevent, or `out` left untouched. */
static void
test_read_uevent(const char *node, const char *key, char *out, size_t len)
{
	char path[256], line[256];
	size_t klen = strlen(key);
	FILE *f;

	snprintf(path, sizeof(path), "/sys/class/drm/%s/device/uevent", node);
	f = fopen(path, "r");
	if (!f) {
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		if (strncmp(line, key, klen) != 0 || line[klen] != '=') {
			continue;
		}
		line[strcspn(line, "\n")] = '\0';
		snprintf(out, len, "%s", line + klen + 1);
		break;
	}
	fclose(f);
}

/* --- framebuffer capture ----------------------------------------------- */

/* The capture is done at commit time: the rendered buffer is valid only
 * until the next commit (the swapchain recycles it, and wlroots deletes
 * the GL texture along with the buffer). So the request is recorded, and the commit
 * listener does the readback. */
static char test_dump_path[512];
static bool test_dump_pending;
static bool test_dump_ok;

static bool test_settle_pending;

/* Adds an ACK to the response and writes it immediately: used for
 * responses that arrive asynchronously (on frame commit), when the read
 * handler has already finished writing the synchronous responses. */
static void
test_flush_reply(void);

static void
test_reply_send_now(void)
{
	control_reply_send(test_control);
}

/* Request a frame commit on the output, with full-screen damage: the
 * next frame definitely contains all commands received so far. The ACK is given by
 * the commit listener, so no sleeps are needed in the harness. */
static void
test_request_frame(struct wlr_output *output)
{
	Monitor *m;

	if (!output) {
		return;
	}
	m = output->data;
	if (m != NULL && m->scene_output != NULL) {
		pixman_region32_t region;
		int width, height;

		/* The damage is in scene coordinates, which are the effective ones:
		 * a 90/270 transform swaps them, so output->width/height (the mode)
		 * would leave a strip of the scene undamaged. */
		wlr_output_effective_resolution(output, &width, &height);
		pixman_region32_init_rect(&region, 0, 0, width, height);
		wlr_scene_output_damage(m->scene_output, &region);
		pixman_region32_fini(&region);
	}
	wlr_output_schedule_frame(output);
}

static void
test_dump_write(struct wlr_output *output, struct wlr_buffer *buffer)
{
	struct wlr_renderer *renderer = output->renderer;
	struct wlr_texture *texture;
	int width, height;
	size_t size, bpp;
	unsigned char *data;
	uint32_t fmt;
	struct wlr_box src = {0, 0, 0, 0};
	bool ok;
	FILE *f;

	if (!renderer || !buffer) {
		return;
	}

	texture = wlr_texture_from_buffer(renderer, buffer);
	if (!texture) {
		return;
	}

	width = (int)texture->width;
	height = (int)texture->height;
	if (width <= 0 || height <= 0) {
		wlr_texture_destroy(texture);
		return;
	}

	/* we write PPM (P6) — simple, dependency-free, and convertible with PIL.
	 * The read format can be 32-bit (XRGB8888, ABGR8888) or 24-bit (BGR888,
	 * RGB888), and the stride must match the format exactly: the buffer, the
	 * stride and the pixel step are all derived from it, not assumed to be 4. */
	fmt = wlr_texture_preferred_read_format(texture);
	bpp = (fmt == DRM_FORMAT_BGR888 || fmt == DRM_FORMAT_RGB888) ? 3 : 4;
	size = (size_t)width * height * bpp;
	data = calloc(1, size);
	if (!data) {
		wlr_texture_destroy(texture);
		return;
	}

	src.width = width;
	src.height = height;
	ok = wlr_texture_read_pixels(texture,
		&(struct wlr_texture_read_pixels_options) {
			.data = data,
			.format = fmt,
			.stride = width * bpp,
			.src_box = src,
		});

	wlr_texture_destroy(texture);

	if (!ok) {
		free(data);
		return;
	}

	f = fopen(test_dump_path, "wb");
	if (!f) {
		free(data);
		return;
	}
	fprintf(f, "P6\n%d %d\n255\n", width, height);
	for (int y = 0; y < height; y++) {
		for (int x = 0; x < width; x++) {
			unsigned char *px = data + ((size_t)y * width + x) * bpp;
			unsigned char rgb[3];
			/* The layout of a DRM format is little-endian: XRGB8888 (and
			 * ARGB8888) is stored as B,G,R[,A], ABGR8888 ("RGBA" for GL) as
			 * R,G,B,A. The renderers do not agree on which one they hand
			 * back — GLES2 reports its readback format, Vulkan the texture's
			 * own — so the bytes are taken in the order the format names,
			 * not in the order one renderer happens to produce. */
			switch (fmt) {
			case DRM_FORMAT_XRGB8888:
			case DRM_FORMAT_ARGB8888:
			case DRM_FORMAT_BGR888:
				rgb[0] = px[2]; rgb[1] = px[1]; rgb[2] = px[0];
				break;
			default:
				rgb[0] = px[0]; rgb[1] = px[1]; rgb[2] = px[2];
				break;
			}
			fwrite(rgb, 1, 3, f);
		}
	}
	fclose(f);
	free(data);
	test_dump_ok = true;
}

/* --- frame time sampling ------------------------------------------------ */

/* The samples come from rendermon() (dwl.c): the render time of the previous
 * frame, GPU included when the renderer has a timer. Only recorded while a
 * perf workload runs (perf_start .. perf_stop), so the normal path pays
 * nothing. */
#define TEST_PERF_MAX_SAMPLES 4096
static int64_t test_perf_samples[TEST_PERF_MAX_SAMPLES];
static int test_perf_sample_count;
static bool test_perf_pending; /* perf_frame is waiting for its commit */

/* Takes the reading out of a slot and gives the slot back. The duration is only
 * there once the GPU has finished that frame, and waiting for it here is what
 * turns "the GPU was still running" into a sample instead of a gap: on a slow
 * GPU a whole-output workload used to report none at all. Bounded, because a
 * frame whose timestamps never arrive (its pass was never submitted) must not
 * hang the compositor - the same bound the renderer uses before destroying a
 * timer. */
static void
test_perf_timer_release(struct perf_timer *slot)
{
	int64_t duration;

	if (!slot->measuring) {
		return;
	}
	slot->measuring = false;

	if (slot->timer.render_timer == NULL && slot->timer.pre_render_duration == 0) {
		/* nothing was measured: the commit never got to create the timer */
		return;
	}

	wlr_scene_timer_wait(&slot->timer, 200 * 1000 * 1000);
	duration = wlr_scene_timer_get_duration_ns(&slot->timer);
	wlr_scene_timer_finish(&slot->timer);
	slot->timer = (struct wlr_scene_timer){0};

	if (duration > 0 && test_perf_sample_count < TEST_PERF_MAX_SAMPLES) {
		test_perf_samples[test_perf_sample_count++] = duration;
	}
}

/* The timer this monitor's next frame is measured with (called from rendermon
 * in dwl.c). */
static struct wlr_scene_timer *
test_perf_timer_next(Monitor *m)
{
	struct perf_timer *slot = &m->perf_timers[m->perf_next++ % PERF_TIMERS];

	test_perf_timer_release(slot);
	slot->measuring = true;
	return &slot->timer;
}

/* A workload starts and ends with whatever was in flight from before: the
 * readings of those frames belong to the previous workload (or to no workload
 * at all), so they are waited for and thrown away. */
static void
test_perf_release_all(void)
{
	Monitor *m;
	int i;

	wl_list_for_each(m, &mons, link)
		for (i = 0; i < PERF_TIMERS; i++)
			test_perf_timer_release(&m->perf_timers[i]);
}

static struct wl_listener test_output_commit;
static struct wl_listener test_output_destroy;
/* The output the two listeners sit on, or NULL. A wl_listener lives in one
 * signal list at a time, and the ACK belongs to the output the pending command
 * is about: a capture of the second output cannot be answered by the first
 * one's commit. So the listeners move to the output that is being waited for. */
static struct wlr_output *test_output_watched;

static void test_output_unwatch(void);
static void test_output_commit_notify(struct wl_listener *listener, void *data);
static void test_output_destroy_notify(struct wl_listener *listener, void *data);

static void
test_output_watch(struct wlr_output *output)
{
	test_output_unwatch();
	if (output == NULL) {
		return;
	}

	test_output_commit.notify = test_output_commit_notify;
	test_output_destroy.notify = test_output_destroy_notify;
	wl_signal_add(&output->events.commit, &test_output_commit);
	wl_signal_add(&output->events.destroy, &test_output_destroy);
	test_output_watched = output;
}

static void
test_output_unwatch(void)
{
	if (test_output_watched == NULL) {
		return;
	}

	wl_list_remove(&test_output_commit.link);
	wl_list_remove(&test_output_destroy.link);
	test_output_watched = NULL;
}

static void
test_output_commit_notify(struct wl_listener *listener, void *data) {
	struct wlr_output_event_commit *event = data;
	bool answered = false;

	if (!test_dump_pending && !test_settle_pending && !test_perf_pending) {
		return;
	}
	if (event->state == NULL || !(event->state->committed & WLR_OUTPUT_STATE_BUFFER)) {
		return;
	}

	if (test_dump_pending) {
		/* the buffer in state is the rendered one; wlroots unlocks it only
		 * after emitting the event, so it is still valid here */
		test_dump_write(event->output, event->state->buffer);
		test_dump_pending = false;
		if (test_dump_ok) {
			test_reply_ok("dump_framebuffer");
		} else {
			test_reply_err("dump_framebuffer", "readback failed");
		}
		answered = true;
	}
	if (test_settle_pending) {
		test_settle_pending = false;
		test_reply_ok("settle");
		answered = true;
	}
	if (test_perf_pending) {
		test_perf_pending = false;
		test_reply_ok("perf_frame");
		answered = true;
	}
	if (answered) {
		test_reply_send_now();
		/* the command is answered: nothing else waits on this output */
		test_output_unwatch();
	}
}

static void
test_output_destroy_notify(struct wl_listener *listener, void *data) {
	/* the output the pending command waits for is gone: nothing will answer
	 * it, and the links belong to a signal list that is going away */
	test_output_watched = NULL;
	wl_list_remove(&test_output_commit.link);
	wl_list_remove(&test_output_destroy.link);
}

/* --- commands ---------------------------------------------------------- */

/* wlr_backend_autocreate() wraps what it creates in a multi backend, and only
 * the headless backend inside it can add an output at runtime. */
static void
test_pick_headless_backend(struct wlr_backend *sub, void *data)
{
	struct wlr_backend **headless = data;

	if (*headless == NULL && wlr_backend_is_headless(sub)) {
		*headless = sub;
	}
}

static Monitor *
test_find_monitor(const char *name)
{
	Monitor *m;
	wl_list_for_each(m, &mons, link) {
		if (!name || !*name || !m->wlr_output->name) {
			continue;
		}
		if (strcmp(m->wlr_output->name, name) == 0) {
			return m;
		}
	}
	return selmon;
}

/* Closes a spawn_client when a process from the group we started appears.
 * `id` is the compositor id for toplevels; for layer
 * surfaces (fuzzel, mako) it is 0 = not addressable (they have no move/focus). */
static void
test_spawn_ack(pid_t pid, int id)
{
	if (!test_spawn_pending || test_spawn_slot < 0 || pid <= 0) {
		return;
	}
	/* the child starts with setsid(), so it is the group leader; the
	 * real process (foot, fuzzel etc.) inherits the group */
	if (getpgid(pid) != test_spawn_pgid) {
		return;
	}
	test_spawn_pending = false;
	test_clients[test_spawn_slot].id = id;
	test_spawn_slot = -1;
	test_replyf("OK spawn_client %d\n", id);
	test_reply_send_now();
}

/* Called from createnotify (dwl.c) for each new client. */
static void
test_client_created(Client *c)
{
	test_spawn_ack(c->pid, c->id);
}

/* Called from createlayersurface (dwl.c): a layer-shell is not a Client, but it still
 * must close spawn_client, otherwise the harness waits forever. */
static void
test_layer_created(struct wlr_surface *surface)
{
	pid_t pid = 0;

	if (!test_spawn_pending || !surface || !surface->resource) {
		return;
	}
	wl_client_get_credentials(wl_resource_get_client(surface->resource),
		&pid, NULL, NULL);
	test_spawn_ack(pid, 0);
}

static Client *
test_find_client(int id)
{
	Client *c;
	wl_list_for_each(c, &clients, link) {
		if (c->id == id) {
			return c;
		}
	}
	return NULL;
}

/* A `move`/`resize` is ACKed only from applygeom(): the requested geometry is
 * put into the scene there, not in resize() (which only sends the configure and
 * leaves the transaction to wait for the client's commit). An immediate ACK would leave
 * the harness capturing the old geometry if the client is slow (Firefox).
 * 0 = nothing pending; client ids start at 1. */
static char test_geom_cmd[16];
static int test_geom_id;

/* Called from applygeom() (dwl.c), after the nodes have the new geometry. */
static void
test_geom_applied(Client *c)
{
	if (test_geom_id == 0 || !c || c->id != test_geom_id) {
		return;
	}
	test_geom_id = 0;
	test_reply_ok(test_geom_cmd);
	test_geom_cmd[0] = '\0';
	test_reply_send_now();
}

/* The client disappeared (kill, unmap, protocol error) before the transaction
 * was applied: without this, the harness would wait for an ACK that never comes. */
static void
test_geom_aborted(Client *c)
{
	if (test_geom_id == 0 || !c || c->id != test_geom_id) {
		return;
	}
	test_geom_id = 0;
	test_reply_err(test_geom_cmd,
		"client disappeared before geometry was applied");
	test_geom_cmd[0] = '\0';
	test_reply_send_now();
}

static void
test_cmd_dump(struct wlr_output *output, const char *path, bool full_damage)
{
	Monitor *m;

	if (!output) {
		test_reply_err("dump_framebuffer", "no output");
		return;
	}

	/* capture at the next commit (the rendered buffer is valid only until then);
	 * the ACK comes from the listener, after the capture is written */
	/* the ACK comes from this output's commit, not from whichever commits
	 * first: with two outputs, the first one would answer for the second */
	test_output_watch(output);
	snprintf(test_dump_path, sizeof(test_dump_path), "%s", path);
	test_dump_pending = true;
	test_dump_ok = false;

	if (full_damage) {
		test_request_frame(output);
		return;
	}

	/* A dump that does not redraw everything: one pixel in the corner makes the
	 * commit happen, and the rest of the buffer keeps what the frames since the
	 * last full render produced — that is, the result of the *natural* damage.
	 * wlroots asks the backend to repaint the union over the swapchain, so the
	 * pixels of the other buffers survive too. This is the only way to look at
	 * what a partial render left on screen; `dump_framebuffer` full-damages the
	 * output and can only ever show a complete frame. */
	m = output->data;
	if (m != NULL && m->scene_output != NULL) {
		pixman_region32_t region;
		pixman_region32_init_rect(&region, 0, 0, 1, 1);
		wlr_scene_output_damage(m->scene_output, &region);
		pixman_region32_fini(&region);
	}
	wlr_output_schedule_frame(output);
}

/* popups still present, nested ones included: a scenario that opens or closes a
 * menu waits for this instead of sleeping (the client's change reaches the
 * compositor asynchronously) */
static int
test_count_popups(struct wlr_xdg_surface *surface)
{
	int count = 0;
	struct wlr_xdg_popup *popup;

	if (surface == NULL) {
		return 0;
	}
	wl_list_for_each(popup, &surface->popups, link) {
		count++;
		if (popup->base != NULL) {
			count += test_count_popups(popup->base);
		}
	}
	return count;
}

static int
test_count_client_popups(void)
{
	Client *c;
	int count = 0;

	wl_list_for_each(c, &clients, link) {
		if (client_is_x11(c) || c->surface.xdg == NULL) {
			continue;
		}
		count += test_count_popups(c->surface.xdg);
	}
	return count;
}

/* how many background layer surfaces (wallpaper) are mapped now */
static int
test_count_backgrounds(void)
{
	int count = 0;
	Monitor *m;
	wl_list_for_each(m, &mons, link) {
		LayerSurface *l;
		wl_list_for_each(l, &m->layers[LyrBg], link) {
			if (l->mapped) {
				count++;
			}
		}
	}
	return count;
}

/* the wallpapers we started, so we can stop them */
#define TEST_MAX_WALLPAPERS 8
static pid_t test_wallpaper_pids[TEST_MAX_WALLPAPERS];
static int test_wallpaper_count;

static void
test_stop_wallpapers(void)
{
	for (int i = 0; i < test_wallpaper_count; i++) {
		if (test_wallpaper_pids[i] > 0) {
			kill(-test_wallpaper_pids[i], SIGTERM);
			test_wallpaper_pids[i] = 0;
		}
	}
	test_wallpaper_count = 0;
}

/* Diagnostic: writes a client's scene tree to the log, with positions,
 * dimensions and per-corner radii. For cases like "this subsurface does not
 * get rounding": you can see exactly which node does not reach the corner. */
static void
test_scene_dump_node(struct wlr_scene_node *node, int depth)
{
	struct wlr_scene_node *child;
	const char *type = "?";

	switch (node->type) {
	case WLR_SCENE_NODE_TREE: type = "tree"; break;
	case WLR_SCENE_NODE_RECT: type = "rect"; break;
	case WLR_SCENE_NODE_BUFFER: type = "buffer"; break;
	case WLR_SCENE_NODE_SHADOW: type = "shadow"; break;
	case WLR_SCENE_NODE_BLUR: type = "blur"; break;
	case WLR_SCENE_NODE_OPTIMIZED_BLUR: type = "oblur"; break;
	}
	/* stderr: the control channel responds with a single line, and dwl's
	 * log level is WLR_ERROR, so wlr_log(WLR_INFO) would not be visible */
	fprintf(stderr, "scene_tree: %*s%s x=%d y=%d\n", depth * 2, "", type,
		node->x, node->y);
	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *b = wlr_scene_buffer_from_node(node);
		fprintf(stderr, "scene_tree: %*s  dst=%dx%d radius=%u,%u,%u,%u\n",
			depth * 2, "", b->dst_width, b->dst_height,
			b->corners.top_left, b->corners.top_right,
			b->corners.bottom_right, b->corners.bottom_left);
	}
	if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wlr_scene_tree_from_node(node);
		wl_list_for_each(child, &tree->children, link) {
			test_scene_dump_node(child, depth + 1);
		}
	}
}

/* The child started with fork() inherits all of the compositor's fds
 * (the control socket, the Wayland sockets). If it keeps them, closing them
 * on exit shrinks the compositor's fds, and the next writes to
 * the control socket hit a SIGPIPE and kill dwl without a message. */
static void
test_close_inherited_fds(void) {
	for (int fd = 3; fd < 1024; fd++) {
		close(fd);
	}
}

/* Output transform names, as the harness writes them in a scenario. The
 * underscore variants are accepted too, so a YAML value does not have to be
 * quoted differently from the step name. */
static bool
test_transform_from_name(const char *name, enum wl_output_transform *transform)
{
	static const struct {
		const char *name;
		enum wl_output_transform transform;
	} names[] = {
		{ "normal", WL_OUTPUT_TRANSFORM_NORMAL },
		{ "90", WL_OUTPUT_TRANSFORM_90 },
		{ "180", WL_OUTPUT_TRANSFORM_180 },
		{ "270", WL_OUTPUT_TRANSFORM_270 },
		{ "flipped", WL_OUTPUT_TRANSFORM_FLIPPED },
		{ "flipped-90", WL_OUTPUT_TRANSFORM_FLIPPED_90 },
		{ "flipped_90", WL_OUTPUT_TRANSFORM_FLIPPED_90 },
		{ "flipped-180", WL_OUTPUT_TRANSFORM_FLIPPED_180 },
		{ "flipped_180", WL_OUTPUT_TRANSFORM_FLIPPED_180 },
		{ "flipped-270", WL_OUTPUT_TRANSFORM_FLIPPED_270 },
		{ "flipped_270", WL_OUTPUT_TRANSFORM_FLIPPED_270 },
	};

	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
		if (strcmp(name, names[i].name) == 0) {
			*transform = names[i].transform;
			return true;
		}
	}
	return false;
}

/* ---- the commands ------------------------------------------------------
 *
 * One handler per command, registered by name (see test_commands): the channel
 * finds the name, hands the handler the argv it split and sends what the handler
 * writes. The socket, the framing and the flush are the library's.
 */

/* The n-th argument, or NULL when the line did not have it: a command answers
 * with a usage line instead of reading past what it was given. argv[0] is the
 * command's own name, so the values start at 1. */
#define TEST_ARG(n) ((n) < argc ? argv[n] : NULL)

static void
cmd_set_env(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *pair = TEST_ARG(1);
	char *eq, *name, *value;

	if (!pair) {
	 test_reply_err(cmd, "usage: set_env NAME=VALUE");
		return;
	}
	eq = strchr(pair, '=');
	if (!eq) {
		test_reply_err(cmd, "set_env: expected NAME=VALUE");
		return;
	}
	*eq = '\0';
	name = pair;
	value = eq + 1;
	/* the environment for spawned clients: Firefox chooses the backend
	 * based on WAYLAND_DISPLAY, and in the test it must connect to
	 * the test compositor, not to the ambient session */
	if (setenv(name, value, 1) != 0) {
		test_reply_err(cmd, "set_env: %s", strerror(errno));
		return;
	}
	test_reply_ok(cmd);
}

static void
cmd_set_wallpaper(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *path = TEST_ARG(1);
	char cmdline[1024];
	pid_t pid;

	if (!path) {
		test_reply_err(cmd, "usage: set_wallpaper <path>");
		return;
	}
	/* start a background layer-shell client with the wallpaper.
	 * We do NOT use system(): it would block the compositor's event loop
	 * (and therefore the ACK response), and the harness would get out of sync. */
	snprintf(cmdline, sizeof(cmdline), "wbg '%s'", path);
	test_stop_wallpapers();
	pid = fork();
	if (pid < 0) {
		test_reply_err(cmd, "fork failed");
		return;
	}
	if (pid == 0) {
		setsid();
		setenv("PATH", "/usr/local/bin:/usr/bin:/bin", 1);
		test_close_inherited_fds();
		execl("/bin/sh", "/bin/sh", "-c", cmdline, NULL);
		_exit(127);
	}
	if (test_wallpaper_count < TEST_MAX_WALLPAPERS) {
		test_wallpaper_pids[test_wallpaper_count++] = pid;
	}

	/* immediate ACK: the harness waits for the mapping with `frame_stats` /
	 * `settle`, from outside. A loop here would block the compositor's
	 * event loop exactly when the client should map. */
	test_reply_ok(cmd);
}

static void
cmd_kill_wallpaper(struct control *control, int argc, char **argv, void *data)
{
	/* stop the wallpaper without starting another: reproduces the case where
	 * the background disappears and the blur should refresh */
	test_stop_wallpapers();
	test_reply_ok(argv[0]);
}

/* Everything after the command name, joined with single spaces: a command that
 * runs a shell line needs it whole, and the channel's split does not know what
 * quoting is. NULL when the line was cut at the library's argument limit — the
 * rest would be a command missing its tail. */
static char *
test_rest_of_line(int argc, char **argv)
{
	size_t len = 1, n;
	char *rest, *p;
	int i;

	if (argc < 2) {
		return NULL;
	}
	if (argc >= CONTROL_MAX_ARGV) {
		return NULL;
	}
	for (i = 1; i < argc; i++) {
		len += strlen(argv[i]) + 1;
	}
	rest = malloc(len);
	if (rest == NULL) {
		return NULL;
	}
	p = rest;
	for (i = 1; i < argc; i++) {
		if (i > 1) {
			*p++ = ' ';
		}
		n = strlen(argv[i]);
		memcpy(p, argv[i], n);
		p += n;
	}
	*p = '\0';
	return rest;
}

static void
cmd_spawn_client(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *rest = test_rest_of_line(argc, argv);
	pid_t pid;

	if (!rest) {
		test_reply_err(cmd, argc >= CONTROL_MAX_ARGV
			? "too many arguments" : "usage: spawn_client <cmd> [args...]");
		return;
	}
	pid = fork();
	if (pid < 0) {
		free(rest);
		test_reply_err(cmd, "fork failed");
		return;
	}
	if (pid == 0) {
		setsid();
		setenv("PATH", "/usr/local/bin:/usr/bin:/bin", 1);
		/* GTK clients (Firefox) choose the backend based on
		 * WAYLAND_DISPLAY: without GDK_BACKEND=wayland they can start on
		 * X11 or on the headless backend, and then they do not connect
		 * to the test compositor at all (0 clients, blank screen). */
		setenv("GDK_BACKEND", "wayland", 1);
		setenv("MOZ_ENABLE_WAYLAND", "1", 1);
		test_close_inherited_fds();
		execl("/bin/sh", "/bin/sh", "-c", rest, NULL);
		_exit(127);
	}
	free(rest);
	if (test_client_count >= TEST_MAX_CLIENTS) {
		test_reply_err(cmd, "too many clients");
		return;
	}
	/* the ACK comes from test_client_created(), with the compositor id:
	 * the harness must use the same id everywhere (move,
	 * focus, kill), not the spawn index. */
	test_spawn_slot = test_client_count;
	test_clients[test_spawn_slot].pid = pid;
	test_clients[test_spawn_slot].id = 0;
	test_client_count++;
	test_spawn_pgid = pid;
	test_spawn_pending = true;
}

static void
cmd_kill_client(struct control *control, int argc, char **argv, void *data)
{
	char *ids = TEST_ARG(1);
	int killed = 0;
	int i;
	char *tok;

	if (!ids) {
		test_reply_err(argv[0], "usage: kill_client <id>");
		return;
	}
	/* strtok by hand: the id list is comma-separated and argv only split on
	 * spaces, and the library's line is the buffer it points into */
	for (tok = strtok(ids, ","); tok; tok = strtok(NULL, ",")) {
		int id = atoi(tok);
		for (i = 0; i < test_client_count; i++) {
			if (test_clients[i].id == id && id != 0) {
				kill(-test_clients[i].pid, SIGTERM);
				killed++;
			}
		}
	}
	test_replyf("OK kill_client %d\n", killed);
}

static void
cmd_focus(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *ids = TEST_ARG(1);
	int id;
	Client *c;

	if (!ids) {
		test_reply_err(cmd, "usage: %s <id>", cmd);
		return;
	}
	id = atoi(ids);
	c = test_find_client(id);
	if (!c) {
		test_reply_err(cmd, "no client %d", id);
		return;
	}
	focusclient(c, NULL, 1);
	test_reply_ok(cmd);
}

static void
cmd_scene_tree(struct control *control, int argc, char **argv, void *data)
{
	char *ids = TEST_ARG(1);
	int id;
	Client *c;

	if (!ids) {
		test_reply_err(argv[0], "usage: scene_tree <id>");
		return;
	}
	id = atoi(ids);
	c = test_find_client(id);
	if (!c || !c->scene) {
		test_reply_err(argv[0], "no client %d", id);
		return;
	}
	fprintf(stderr, "scene_tree client %d: geom=%d,%d %dx%d bw=%u\n",
		c->id, c->geom.x, c->geom.y, c->geom.width, c->geom.height, c->bw);
	test_scene_dump_node(&c->scene->node, 0);
	test_reply_ok(argv[0]);
}

static void
cmd_signal_client(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *ids = TEST_ARG(1);
	char *signame = TEST_ARG(2);
	int id, signo = 0;
	Client *c;

	if (!ids || !signame) {
		test_reply_err(cmd, "usage: signal_client <id> <USR1|USR2|HUP|TERM|number>");
		return;
	}
	id = atoi(ids);
	c = test_find_client(id);
	if (!c) {
		test_reply_err(cmd, "no client %d", id);
		return;
	}
	/* the test client (tools/test_window) changes its buffer on SIGUSR1:
	 * this is how damage is tested without depending on time */
	if (strcmp(signame, "USR1") == 0) {
		signo = SIGUSR1;
	} else if (strcmp(signame, "USR2") == 0) {
		signo = SIGUSR2;
	} else if (strcmp(signame, "HUP") == 0) {
		signo = SIGHUP;
	} else if (strcmp(signame, "TERM") == 0) {
		signo = SIGTERM;
	} else {
		signo = atoi(signame);
	}
	if (signo <= 0) {
		test_reply_err(cmd, "unknown signal: %s", signame);
		return;
	}
	if (c->pid <= 0 || kill(c->pid, signo) < 0) {
		test_reply_err(cmd, "kill(%d, %d) failed: %s", c->pid, signo,
			strerror(errno));
		return;
	}
	test_reply_ok(cmd);
}

static void
cmd_move(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *ids = TEST_ARG(1);
	char *a = TEST_ARG(2);
	char *b = TEST_ARG(3);
	struct wlr_box geo;
	int id;
	Client *c;

	if (!ids || !a || !b) {
		test_reply_err(cmd, "usage: %s <id> <a> <b>", cmd);
		return;
	}
	id = atoi(ids);
	c = test_find_client(id);
	if (!c) {
		test_reply_err(cmd, "no client %d", id);
		return;
	}
	/* goes through resize(), which updates both the client and the scene:
	 * writing directly to c->geom did not reach the client */
	geo = c->geom;
	if (strcmp(cmd, "move") == 0) {
		geo.x = atoi(a);
		geo.y = atoi(b);
	} else {
		geo.width = atoi(a);
		geo.height = atoi(b);
	}
	if (!c->mon || !client_surface(c)->mapped) {
		/* resize() does nothing for an unmapped client; an ACK would
		 * hide exactly the error the channel must report */
		test_reply_err(cmd, "client %d is not mapped", id);
		return;
	}
	resize(c, geo, 0);
	/* applygeom() runs synchronously when no new buffer is needed;
	 * otherwise the ACK comes from applygeom(), after the client's commit
	 * or after TRANSACTION_TIMEOUT. */
	if (wlr_box_equal(&c->geom, &c->current)
			&& c->scene->node.x == c->geom.x
			&& c->scene->node.y == c->geom.y) {
		test_reply_ok(cmd);
		return;
	}
	test_geom_id = c->id;
	snprintf(test_geom_cmd, sizeof(test_geom_cmd), "%s", cmd);
}

static void
cmd_float(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *ids = TEST_ARG(1);
	char *flag = TEST_ARG(2);
	int id;
	Client *c;

	if (!ids) {
		test_reply_err(cmd, "usage: float <id> [0|1]");
		return;
	}
	id = atoi(ids);
	c = test_find_client(id);
	if (!c) {
		test_reply_err(cmd, "no client %d", id);
		return;
	}
	/* without `float`, move/resize would be canceled by tiling at arrange() */
	setfloating(c, flag ? atoi(flag) : 1);
	test_reply_ok(cmd);
}

static void
cmd_fullscreen(struct control *control, int argc, char **argv, void *data)
{
	const char *cmd = argv[0];
	char *ids = TEST_ARG(1);
	int id;
	Client *c;

	if (!ids) {
		test_reply_err(cmd, "usage: %s <id>", cmd);
		return;
	}
	id = atoi(ids);
	c = test_find_client(id);
	if (!c) {
		test_reply_err(cmd, "no client %d", id);
		return;
	}
	setfullscreen(c, strcmp(cmd, "fullscreen") == 0);
	test_reply_ok(cmd);
}

static void
cmd_dump_framebuffer(struct control *control, int argc, char **argv, void *data)
{
	/* the full mode: damage over the whole output before the capture */
	char *name = TEST_ARG(1);
	char *path = TEST_ARG(2);
	Monitor *m;

	if (!name || !path) {
		test_reply_err(argv[0], "usage: dump_framebuffer <output> <path>");
		return;
	}
	m = test_find_monitor(name);
	test_cmd_dump(m ? m->wlr_output : NULL, path, true);
}

static void
cmd_dump_partial(struct control *control, int argc, char **argv, void *data)
{
	/* like dump_framebuffer, but the frame keeps the damage the
	 * compositor produced by itself (a scenario compares it with the
	 * full render of the same state) */
	char *name = TEST_ARG(1);
	char *path = TEST_ARG(2);
	Monitor *m;

	if (!name || !path) {
		test_reply_err(argv[0], "usage: dump_partial <output> <path>");
		return;
	}
	m = test_find_monitor(name);
	test_cmd_dump(m ? m->wlr_output : NULL, path, false);
}

static void
cmd_damage_full(struct control *control, int argc, char **argv, void *data)
{
	/* full-screen damage: used before a capture, so
	 * the next frame is definitely fully re-rendered. It does NOT touch
	 * the clients' buffers (an earlier version removed them from the scene
	 * and emptied the windows until the client's next commit). */
	Monitor *m;

	wl_list_for_each(m, &mons, link) {
		test_request_frame(m->wlr_output);
	}
	test_reply_ok(argv[0]);
}

static void
cmd_output_transform(struct control *control, int argc, char **argv,
		void *data)
{
	/* Rotate or mirror the outputs. The scene, the layout box and the
	 * rendered buffer all follow, so a scenario can pixel-test the corner
	 * radii in the buffer's own (rotated) coordinates: the radii are set
	 * in scene space and the renderer maps them into that buffer. */
	char *name = TEST_ARG(1);
	enum wl_output_transform transform;
	Monitor *m;

	if (!name || !test_transform_from_name(name, &transform)) {
		test_reply_err(argv[0], "usage: output_transform "
			"<normal|90|180|270|flipped[-90|-180|-270]>");
		return;
	}
	wl_list_for_each(m, &mons, link) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_transform(&state, transform);
		if (!wlr_output_commit_state(m->wlr_output, &state)) {
			wlr_output_state_finish(&state);
			test_reply_err(argv[0], "%s: the transform was rejected",
				m->wlr_output->name);
			return;
		}
		wlr_output_state_finish(&state);
	}
	/* The monitor box, the root background, the blur cache and the layer
	 * arrangement all derive from the layout box, which the transform
	 * changes. */
	updatemons(NULL, NULL);
	wl_list_for_each(m, &mons, link) {
		test_request_frame(m->wlr_output);
	}
	test_reply_ok(argv[0]);
}

static void
cmd_output_size(struct control *control, int argc, char **argv, void *data)
{
	/* Resize the outputs with a custom mode. The effects of an output are
	 * per size: the renderer rebuilds them on the next frame, destroying the
	 * old images, framebuffers and pipelines while the commands of the last
	 * frames may still be in flight. A scenario can then cover that lifetime
	 * from inside a session, which the headless backend allows. */
	char *wstr = TEST_ARG(1);
	char *hstr = TEST_ARG(2);
	int width, height;
	Monitor *m;

	if (!wstr || !hstr || (width = atoi(wstr)) <= 0
			|| (height = atoi(hstr)) <= 0) {
		test_reply_err(argv[0], "usage: output_size <width> <height>");
		return;
	}
	wl_list_for_each(m, &mons, link) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_custom_mode(&state, width, height, 0);
		if (!wlr_output_commit_state(m->wlr_output, &state)) {
			wlr_output_state_finish(&state);
			test_reply_err(argv[0], "%s: the size was rejected",
				m->wlr_output->name);
			return;
		}
		wlr_output_state_finish(&state);
	}
	/* The monitor box, the root background, the blur cache and the layer
	 * arrangement all follow the new size */
	updatemons(NULL, NULL);
	wl_list_for_each(m, &mons, link) {
		test_request_frame(m->wlr_output);
	}
	test_reply_ok(argv[0]);
}

static void
cmd_add_output(struct control *control, int argc, char **argv, void *data)
{
	/* Another headless output, laid out next to the ones already there.
	 * Each output has its own scene output, its own damage and its own
	 * commit, and the effects' buffers (the blur chain, the shadow, the
	 * cached backdrop) are per output too: a scenario can then check that a
	 * window crossing the seam is drawn on both and that a change reaches
	 * the damage of each output, not of "the" output. Only the headless
	 * backend can add an output while running. */
	char *wstr = TEST_ARG(1);
	char *hstr = TEST_ARG(2);
	int width, height;
	struct wlr_backend *headless = NULL;
	struct wlr_output *output;
	Monitor *m;

	if (!wstr || !hstr || (width = atoi(wstr)) <= 0
			|| (height = atoi(hstr)) <= 0) {
		test_reply_err(argv[0], "usage: add_output <width> <height>");
		return;
	}
	if (wlr_backend_is_headless(backend)) {
		headless = backend;
	} else if (wlr_backend_is_multi(backend)) {
		wlr_multi_for_each_backend(backend, test_pick_headless_backend,
			&headless);
	}
	if (headless == NULL) {
		test_reply_err(argv[0], "add_output needs the headless backend");
		return;
	}
	output = wlr_headless_add_output(headless, width, height);
	if (output == NULL) {
		test_reply_err(argv[0], "the backend refused the output");
		return;
	}
	/* createmon() ran inside that call and put the monitor in `mons`;
	 * updatemons() places it in the layout and redraws what depends on it */
	m = test_find_monitor(output->name);
	if (m == NULL || m->scene_output == NULL) {
		test_reply_err(argv[0], "output %s was created but not managed",
			output->name);
		return;
	}
	updatemons(NULL, NULL);
	test_request_frame(output);
	/* the harness aims captures at outputs by name */
	test_replyf("OK %s %s\n", argv[0], output->name);
}

static void
cmd_perf_start(struct control *control, int argc, char **argv, void *data)
{
	/* begin a workload: samples are collected from the next frames */
	Monitor *m;

	test_perf_sampling = false;
	test_perf_release_all();
	wl_list_for_each(m, &mons, link) {
		m->perf_next = 0;
	}
	test_perf_sample_count = 0;
	test_perf_sampling = true;
	test_reply_ok(argv[0]);
}

static void
cmd_perf_frame(struct control *control, int argc, char **argv, void *data)
{
	/* One frame whose damage is the given scene rectangle (the sampling
	 * ring of a window, for instance). The ACK comes at the commit, so a
	 * workload is exactly one frame per command; the render time of that
	 * frame is read on the following one. */
	char *sx = TEST_ARG(1), *sy = TEST_ARG(2);
	char *sw = TEST_ARG(3), *sh = TEST_ARG(4);
	Monitor *m;
	pixman_region32_t region;

	if (!sx || !sy || !sw || !sh) {
		test_reply_err(argv[0], "usage: perf_frame <x> <y> <w> <h>");
		return;
	}
	m = test_find_monitor(NULL);
	if (!m || !m->scene_output) {
		test_reply_err(argv[0], "no output");
		return;
	}
	pixman_region32_init_rect(&region, atoi(sx), atoi(sy), atoi(sw), atoi(sh));
	wlr_scene_output_damage(m->scene_output, &region);
	pixman_region32_fini(&region);
	wlr_output_schedule_frame(m->wlr_output);
	test_output_watch(m->wlr_output);
	test_perf_pending = true;
}

static void
cmd_perf_stop(struct control *control, int argc, char **argv, void *data)
{
	/* stop sampling and write the collected nanoseconds, one per line */
	char *path = TEST_ARG(1);
	FILE *f;
	int i;

	/* the last few frames are still on the GPU: their readings are the last
	 * samples of the workload, so they are waited for rather than lost */
	test_perf_sampling = false;
	test_perf_release_all();
	if (!path) {
		test_reply_err(argv[0], "usage: perf_stop <path>");
		return;
	}
	f = fopen(path, "w");
	if (!f) {
		test_reply_err(argv[0], "%s: %s", path, strerror(errno));
		return;
	}
	for (i = 0; i < test_perf_sample_count; i++) {
		fprintf(f, "%" PRId64 "\n", test_perf_samples[i]);
	}
	fclose(f);
	test_replyf("OK %s %d\n", argv[0], test_perf_sample_count);
}

static void
cmd_animation(struct control *control, int argc, char **argv, void *data)
{
	/* The open animation's length for the windows mapped from now on,
	 * 0 to disable it. config.h decides the value at startup; a scenario
	 * that compares a window with and without one needs both in the same
	 * run, and 0 also takes the animation off the windows running one. */
	char *val = TEST_ARG(1);
	int ms;
	Client *c;

	if (!val) {
		test_reply_err(argv[0], "usage: animation <ms>");
		return;
	}
	ms = atoi(val);
	if (ms < 0) {
		test_reply_err(argv[0], "animation: the length cannot be negative");
		return;
	}
	open_animation_ms = ms;
	if (ms == 0) {
		wl_list_for_each(c, &clients, link)
			open_animation_stop(c);
		animations_running = 0;
	}
	test_reply_ok(argv[0]);
}

static void
cmd_animation_clock(struct control *control, int argc, char **argv, void *data)
{
	/* The clock the animations read: a value pins it, `now` goes back to
	 * the monotonic one. Pin it before a window maps, or the animation
	 * starts in the future and waits at 0 — which is also a state a
	 * scenario may want to capture. */
	char *val = TEST_ARG(1);

	if (!val) {
		test_reply_err(argv[0], "usage: animation_clock <ms|now>");
		return;
	}
	if (strcmp(val, "now") == 0) {
		animation_clock_pinned = false;
	} else {
		animation_clock_pinned = true;
		animation_clock_ms = (int64_t)atoll(val);
	}
	test_reply_ok(argv[0]);
}

static void
cmd_set_blur_xray(struct control *control, int argc, char **argv, void *data)
{
	/* Runtime switch for the A/B of the blur cache: at 1 a floating window
	 * samples the cached backdrop (should_only_blur_bottom_layer), at 0 it
	 * re-blurs its own backdrop every frame. config.h only decides the
	 * value at map time. */
	char *val = TEST_ARG(1);
	int xray = val ? atoi(val) : 1;
	Monitor *m;
	Client *c;

	/* The decorations and the layer arrangement read this on every
	 * update: setting only the nodes would be undone a few frames later */
	blur_xray_enabled = xray;

	wl_list_for_each(c, &clients, link) {
		if (c->decor != NULL) {
			wlr_scene_blur_set_should_only_blur_bottom_layer(
				wlr_scene_decoration_blur(c->decor),
				!c->isfloating || xray);
		}
	}
	wl_list_for_each(m, &mons, link) {
		for (int i = 0; i < 4; i++) {
			LayerSurface *l;
			wl_list_for_each(l, &m->layers[i], link) {
				if (l->blur) {
					wlr_scene_blur_set_should_only_blur_bottom_layer(l->blur, xray);
				}
			}
		}
		if (m->blur_layer) {
			wlr_scene_optimized_blur_mark_dirty(m->blur_layer);
		}
	}
	test_reply_ok(argv[0]);
}

static void
cmd_frame_stats(struct control *control, int argc, char **argv, void *data)
{
	/* a single line: the ACK is delimited by newline. bgs = how many
	 * background surfaces are mapped, clients = how many clients are
	 * managed — the harness waits for these, so it does not guess with
	 * sleeps when a command was applied. */
	Monitor *m;
	Client *c;
	LayerSurface *l;
	char buf[512] = {0};
	size_t len = 0;
	int nclients = 0, nlayers = 0, nmapped = 0;

	wl_list_for_each(c, &clients, link) {
		nclients++;
		/* a client is "mapped" when its surface is mapped: until
		 * then it exists only in the list, and the harness cannot move
		 * or measure anything useful */
		if (client_surface(c)->mapped) {
			nmapped++;
		}
	}
	/* same rule for the layers: a layer surface sits in the list from
	 * the moment it is created, and an unmapped one is not on screen */
	wl_list_for_each(m, &mons, link) {
		for (size_t i = 0; i < LENGTH(m->layers); i++) {
			wl_list_for_each(l, &m->layers[i], link) {
				if (l->mapped) {
					nlayers++;
				}
			}
		}
	}
	wl_list_for_each(m, &mons, link) {
		struct wlr_frame_stats *stats = wlr_output_frame_stats(m->wlr_output);
		int n = snprintf(buf + len, sizeof(buf) - len,
			" %s frames=%lu blur_no_blend=%lu blur_zero_radius=%lu "
			"shadow_no_node=%lu corner_no_round=%lu fx_bytes=%zu",
			m->wlr_output->name, (unsigned long)m->frame_count,
			stats ? (unsigned long)stats->blur_no_blend : 0ul,
			stats ? (unsigned long)stats->blur_zero_radius : 0ul,
			stats ? (unsigned long)stats->shadow_no_node : 0ul,
			stats ? (unsigned long)stats->corner_no_round : 0ul,
			stats ? stats->fx_bytes : (size_t)0);
		if (n > 0) {
			len += n;
			if (len >= sizeof(buf)) {
				len = sizeof(buf) - 1;
				break;
			}
		}
	}
	/* the response is a single line, in the standard format */
	/* animations = how many windows are mid-fade: a scenario that asserts
	 * the animation ended asks for 0, because a program that returns the
	 * frame unchanged at progress 1 cannot be seen in the pixels */
	test_replyf("OK %s%s bgs=%d clients=%d layers=%d mapped=%d popups=%d "
		"animations=%d\n",
		argv[0], buf, test_count_backgrounds(), nclients, nlayers, nmapped,
		test_count_client_popups(), animations_running);
}

static void
cmd_renderer(struct control *control, int argc, char **argv, void *data)
{
	/* Which device the compositor actually renders on, for the harness to
	 * label baselines and perf history: with two GPUs in the machine, the
	 * entries were otherwise indistinguishable. The compositor's log is not
	 * usable for this — dwl logs at INFO only with -d. */
	char node[64] = "", driver[64] = "unknown", pci[64] = "unknown";
	int fd = wlr_renderer_get_drm_fd(drw);

	if (fd < 0) {
		test_reply_err(argv[0], "the renderer has no DRM device");
		return;
	}
	if (!test_drm_node_from_fd(fd, node, sizeof(node))) {
		test_reply_err(argv[0], "cannot resolve the renderer's DRM node");
		return;
	}
	test_read_uevent(node, "DRIVER", driver, sizeof(driver));
	test_read_uevent(node, "PCI_SLOT_NAME", pci, sizeof(pci));
	test_replyf("OK %s node=/dev/dri/%s driver=%s pci=%s\n",
		argv[0], node, driver, pci);
}

static void
cmd_settle(struct control *control, int argc, char **argv, void *data)
{
	/* ACK at the next frame commit, with damage on the whole output:
	 * when the response arrives, everything commanded before is rendered. */
	Monitor *m, *first = NULL;

	wl_list_for_each(m, &mons, link) {
		if (first == NULL) {
			first = m;
		}
		test_request_frame(m->wlr_output);
	}
	if (first == NULL) {
		test_reply_err(argv[0], "no output");
		return;
	}
	/* every output is damaged; the one that answers is the one watched */
	test_output_watch(first->wlr_output);
	test_settle_pending = true;
}

static void
cmd_quit(struct control *control, int argc, char **argv, void *data)
{
	test_reply_ok(argv[0]);
	test_flush_reply();
	wl_display_terminate(test_dpy);
}

/* The names dwl answers to, and what answers them. A name the channel does not
 * find is refused by the library with `unknown command`. */
static const struct {
	const char *name;
	control_command_func_t run;
} test_commands[] = {
	{ "set_env", cmd_set_env },
	{ "set_wallpaper", cmd_set_wallpaper },
	{ "kill_wallpaper", cmd_kill_wallpaper },
	{ "spawn_client", cmd_spawn_client },
	{ "kill_client", cmd_kill_client },
	{ "focus", cmd_focus },
	{ "unfocus", cmd_focus },
	{ "scene_tree", cmd_scene_tree },
	{ "signal_client", cmd_signal_client },
	{ "move", cmd_move },
	{ "resize", cmd_move },
	{ "float", cmd_float },
	{ "fullscreen", cmd_fullscreen },
	{ "restore", cmd_fullscreen },
	{ "dump_framebuffer", cmd_dump_framebuffer },
	{ "dump_partial", cmd_dump_partial },
	{ "damage_full", cmd_damage_full },
	{ "output_transform", cmd_output_transform },
	{ "output_size", cmd_output_size },
	{ "add_output", cmd_add_output },
	{ "perf_start", cmd_perf_start },
	{ "perf_frame", cmd_perf_frame },
	{ "perf_stop", cmd_perf_stop },
	{ "animation", cmd_animation },
	{ "animation_clock", cmd_animation_clock },
	{ "set_blur_xray", cmd_set_blur_xray },
	{ "frame_stats", cmd_frame_stats },
	{ "renderer", cmd_renderer },
	{ "settle", cmd_settle },
	{ "quit", cmd_quit },
};

static void
test_control_init(struct wl_display *control_dpy)
{
	size_t i;

	test_dpy = control_dpy;

	test_control = control_create(control_dpy, TEST_CONTROL_SOCK);
	if (test_control == NULL) {
		wlr_log(WLR_ERROR, "test control: could not listen on %s",
			TEST_CONTROL_SOCK);
		return;
	}

	for (i = 0; i < LENGTH(test_commands); i++) {
		control_add_command(test_control, test_commands[i].name,
			test_commands[i].run, NULL);
	}
}
