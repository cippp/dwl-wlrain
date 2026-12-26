/*
 * See LICENSE file for copyright and license details.
 */
#include <getopt.h>
#include <libinput.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/backend/libinput.h>
#include <wlr/render/allocator.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_alpha_modifier_v1.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_cursor_shape_v1.h>
#include <wlr/types/wlr_data_control_v1.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_drm.h>
#include <wlr/types/wlr_export_dmabuf_v1.h>
#include <wlr/types/wlr_ext_data_control_v1.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_ext_image_copy_capture_v1.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_gamma_control_v1.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_keyboard_group.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_output_management_v1.h>
#include <wlr/types/wlr_output_power_management_v1.h>
#include <wlr/types/wlr_output_swapchain_manager.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_primary_selection.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_relative_pointer_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/fx/blur_data.h>
#include <wlr/types/fx/clipped_region.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_server_decoration.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_single_pixel_buffer_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_activation_v1.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <wlr/util/region.h>
#include <xkbcommon/xkbcommon.h>
#ifdef XWAYLAND
#include <wlr/xwayland.h>
#include <xcb/xcb.h>
#include <xcb/xcb_icccm.h>
#endif

#include "xdg-shell-protocol.h"
#include "util.h"

/* macros */
#define CLEANMASK(mask)         (mask & ~WLR_MODIFIER_CAPS)
#define VISIBLEON(C, M)         ((M) && (C)->mon == (M) && ((C)->tags & (M)->tagset[(M)->seltags]))
#define TAGMASK                 ((1u << TAGCOUNT) - 1)
#define LISTEN(E, L, H)         wl_signal_add((E), ((L)->notify = (H), (L)))

/* enums */
enum { CurNormal, CurPressed, CurMove, CurResize }; /* cursor */
enum { XDGShell, LayerShell, X11 }; /* client types */
enum { LyrBg, LyrBlur, LyrBottom, LyrTile, LyrFloat, LyrTop, LyrFS, LyrUnmanaged, LyrOverlay,
	LyrIMPopup, LyrBlock, NUM_LAYERS }; /* scene layers */
enum { AxisUp, AxisRight, AxisDown, AxisLeft };

typedef union {
	int i;
	uint32_t ui;
	float f;
	const void *v;
} Arg;

typedef struct {
	unsigned int mod;
	unsigned int dir;
	void (*func)(const Arg *);
	const Arg arg;
} Axis;

typedef struct {
	unsigned int mod;
	unsigned int button;
	void (*func)(const Arg *);
	const Arg arg;
} Button;

typedef struct Pertag Pertag;
typedef struct Monitor Monitor;
typedef struct {
	/* Must keep this field first */
	unsigned int type; /* XDGShell or X11* */

	Monitor *mon;
	struct wlr_scene_tree *scene;
	/* Border, shadow and blur as one object: wlr_scene_decoration_create()
	 * built the tree that `scene` points at, and update_client_decorations()
	 * is the only thing that tells it where the window is. NULL for an
	 * unmanaged client, which is drawn without any of it. (Not `decoration`:
	 * that one is the client's xdg decoration object.) */
	struct wlr_scene_decoration *decor;
	struct wlr_scene_tree *scene_surface;
	struct wl_list link;
	struct wl_list flink;
	struct wlr_box geom; /* layout-relative, includes border */
	struct wlr_box prev; /* layout-relative, includes border */
	struct wlr_box current; /* geom currently shown in the scene graph */
	struct wlr_scene_node *snapshot; /* content shown while resizing */
	uint32_t resize_serial; /* nonzero while waiting for a resized buffer */
	uint32_t late_serial; /* one a transaction stopped waiting for */
	struct wlr_box bounds; /* only width and height are used */
	union {
		struct wlr_xdg_surface *xdg;
		struct wlr_xwayland_surface *xwayland;
	} surface;
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wlr_ext_foreign_toplevel_handle_v1 *foreign_toplevel_handle;
	struct wlr_scene *image_capture_scene;
	struct wlr_ext_image_capture_source_v1 *image_capture_source;
	struct wlr_scene_tree *image_capture_tree;
	struct wl_listener commit;
	struct wl_listener map;
	struct wl_listener maximize;
	struct wl_listener move;
	struct wl_listener unmap;
	struct wl_listener destroy;
	struct wl_listener set_title;
	struct wl_listener fullscreen;
	struct wl_listener set_decoration_mode;
	struct wl_listener destroy_decoration;
#ifdef XWAYLAND
	struct wl_listener activate;
	struct wl_listener associate;
	struct wl_listener dissociate;
	struct wl_listener configure;
	struct wl_listener set_geometry;
	struct wl_listener set_hints;
#endif
	unsigned int bw;
	uint32_t tags;
	int isfloating, isurgent, isfullscreen;
	int rules_pending; /* 1 = title-based rules may still arrive, see applyrules() */
	int id; /* unique identifier, for the test-harness (0 = unassigned) */
	pid_t pid; /* the client's pid, for the test-harness (0 = unknown) */

	float opacity;
	int corner_radius;
	int radius; /* inner corner radius of the buffers, see update_client_decorations() */

	/* The open animation: a fade from black while `animation_ms` is not 0, the
	 * length it was started with, and the clock time it started at. The slot
	 * sits on `scene`, so the window and its decoration fade as one. */
	int animation_ms;
	int64_t animation_start;
} Client;

typedef struct {
	uint32_t mod;
	xkb_keysym_t keysym;
	void (*func)(const Arg *);
	const Arg arg;
} Key;

typedef struct {
	struct wlr_keyboard_group *wlr_group;
	struct wlr_keyboard *virtual_keyboard;

	xkb_keysym_t keysyms[2];
	uint32_t mods;
	struct wl_event_source *key_repeat_source;

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
} KeyboardGroup;

typedef struct {
	/* Must keep this field first */
	unsigned int type; /* LayerShell */

	Monitor *mon;
	struct wlr_scene_tree *scene;
	struct wlr_scene_tree *popups;
	struct wlr_scene_layer_surface_v1 *scene_layer;
	struct wlr_scene_blur *blur;
	struct wlr_scene_shadow *shadow;
	struct wl_list link;
	int mapped;
	struct wlr_layer_surface_v1 *layer_surface;

	struct wl_listener destroy;
	struct wl_listener unmap;
	struct wl_listener surface_commit;
} LayerSurface;

typedef struct {
	const char *symbol;
	void (*arrange)(Monitor *);
} Layout;

/* A frame's render timer can only be read once the GPU has finished that frame,
 * and a slow GPU is more than one frame behind: with one timer the next frame
 * finished it before anything was read and the sample was lost. Hence a ring -
 * each measured frame gets its own timer and the reading is taken when the slot
 * comes round again (test-control.c fills it in). */
#define PERF_TIMERS 4
struct perf_timer {
	struct wlr_scene_timer timer;
	bool measuring;
};

struct Monitor {
	struct wl_list link;
	struct wlr_output *wlr_output;
	struct wlr_scene_output *scene_output;
	struct wlr_scene_rect *fullscreen_bg; /* See createmon() for info */
	struct wl_listener frame;
	struct wl_listener destroy;
	struct wl_listener request_state;
	struct wl_listener commit_lock_surface;
	struct wl_listener destroy_lock_surface;
	struct wlr_session_lock_surface_v1 *lock_surface;
	struct wlr_box m; /* monitor area, layout-relative */
	struct wlr_box w; /* window area, layout-relative */
	struct wl_list layers[4]; /* LayerSurface.link */
	const Layout *lt[2];
	Pertag *pertag;
	unsigned int seltags;
	unsigned int sellt;
	uint32_t tagset[2];
	float mfact;
	int gamma_lut_changed;
	int nmaster;
	char ltsymbol[16];
	int asleep;
	struct wlr_scene_optimized_blur *blur_layer;
	/* the number of rendered frames (for the test-harness) */
	unsigned long frame_count;
	/* the frames still in flight while a perf workload runs, one timer each
	 * (for the test-harness) */
	struct perf_timer perf_timers[PERF_TIMERS];
	int perf_next;
};

typedef struct {
	const char *name;
	float mfact;
	int nmaster;
	float scale;
	const Layout *lt;
	enum wl_output_transform rr;
	int x, y;
} MonitorRule;

typedef struct {
	struct wlr_pointer_constraint_v1 *constraint;
	struct wl_listener destroy;
} PointerConstraint;

typedef struct {
	const char *id;
	const char *title;
	uint32_t tags;
	int isfloating;
	int monitor;
	int instance; /* -1 = any instance, otherwise 0-based occurrence */
} Rule;

typedef struct {
	struct wlr_scene_tree *scene;

	struct wlr_session_lock_v1 *lock;
	struct wl_listener new_surface;
	struct wl_listener unlock;
	struct wl_listener destroy;
} SessionLock;

/* function declarations */
static void applybounds(Client *c, struct wlr_box *bbox);
static void applygeom(Client *c);
static void applyrules(Client *c);
static void applysizehints(Client *c, struct wlr_box *box);
static void arrange(Monitor *m);
static void arrangelayer(Monitor *m, struct wl_list *list,
		struct wlr_box *usable_area, int exclusive);
static void arrangelayers(Monitor *m);
static void axisnotify(struct wl_listener *listener, void *data);
static void beginmove(Client *c);
static void buttonpress(struct wl_listener *listener, void *data);
static void capturerequest(struct wl_listener *listener, void *data);
static void chvt(const Arg *arg);
static void checkidleinhibitor(struct wlr_surface *exclude);
static void cleanup(void);
static void cleanupmon(struct wl_listener *listener, void *data);
static void cleanuplisteners(void);
static void closemon(Monitor *m);
static void commitlayersurfacenotify(struct wl_listener *listener, void *data);
static void commitlocksurface(struct wl_listener *listener, void *data);
static void commitnotify(struct wl_listener *listener, void *data);
static void commitpopup(struct wl_listener *listener, void *data);
static void createdecoration(struct wl_listener *listener, void *data);
static void createidleinhibitor(struct wl_listener *listener, void *data);
static void createkeyboard(struct wlr_keyboard *keyboard);
static KeyboardGroup *createkeyboardgroup(void);
static void createlayersurface(struct wl_listener *listener, void *data);
static void createlocksurface(struct wl_listener *listener, void *data);
static void createmon(struct wl_listener *listener, void *data);
static void createnotify(struct wl_listener *listener, void *data);
static void createpointer(struct wlr_pointer *pointer);
static void createpointerconstraint(struct wl_listener *listener, void *data);
static void createpopup(struct wl_listener *listener, void *data);
static void cursorconstrain(struct wlr_pointer_constraint_v1 *constraint);
static void cursorframe(struct wl_listener *listener, void *data);
static void cursorwarptohint(void);
static void destroybackend(struct wl_listener *listener, void *data);
static void destroydecoration(struct wl_listener *listener, void *data);
static void destroydrag(struct wl_listener *listener, void *data);
static void destroyidleinhibitor(struct wl_listener *listener, void *data);
static void destroylayersurfacenotify(struct wl_listener *listener, void *data);
static void destroylock(SessionLock *lock, int unlocked);
static void destroylocksurface(struct wl_listener *listener, void *data);
static void destroynotify(struct wl_listener *listener, void *data);
static void destroypointerconstraint(struct wl_listener *listener, void *data);
static void destroysessionlock(struct wl_listener *listener, void *data);
static void destroykeyboardgroup(struct wl_listener *listener, void *data);
static Monitor *dirtomon(enum wlr_direction dir);
static void focusclient(Client *c, LayerSurface *l, int lift);
static void focusmon(const Arg *arg);
static void focusstack(const Arg *arg);
static Client *focustop(Monitor *m);
static void forgetoffmons(void);
static void fullscreennotify(struct wl_listener *listener, void *data);
static void gpureset(struct wl_listener *listener, void *data);
static void handlesig(int signo);
static void incnmaster(const Arg *arg);
static void inputdevice(struct wl_listener *listener, void *data);
static const Key *keybinding(uint32_t mods, xkb_keysym_t sym);
static void keypress(struct wl_listener *listener, void *data);
static void keypressmod(struct wl_listener *listener, void *data);
static int keyrepeat(void *data);
static void killclient(const Arg *arg);
static void locksession(struct wl_listener *listener, void *data);
static void mapnotify(struct wl_listener *listener, void *data);
static void maximizenotify(struct wl_listener *listener, void *data);
static void monocle(Monitor *m);
static void motionabsolute(struct wl_listener *listener, void *data);
static char **monoff(struct wlr_output *wlr_output);
static void motionnotify(uint32_t time, struct wlr_input_device *device, double sx,
		double sy, double sx_unaccel, double sy_unaccel);
static void motionrelative(struct wl_listener *listener, void *data);
static void moveresize(const Arg *arg);
static void outputmgrapply(struct wl_listener *listener, void *data);
static void outputmgrapplyortest(struct wlr_output_configuration_v1 *config, int test);
static void outputmgrtest(struct wl_listener *listener, void *data);
static void pointerfocus(Client *c, LayerSurface* l, struct wlr_surface *surface,
		double sx, double sy, uint32_t time);
static void printstatus(void);
static void powermgrsetmode(struct wl_listener *listener, void *data);
static void quit(const Arg *arg);
static void refocuspointer(void *data);
static void rendermon(struct wl_listener *listener, void *data);
static void requestdecorationmode(struct wl_listener *listener, void *data);
static void requeststartdrag(struct wl_listener *listener, void *data);
static void requestmonstate(struct wl_listener *listener, void *data);
static void requestmove(struct wl_listener *listener, void *data);
static void resize(Client *c, struct wlr_box geo, int interact);
static void run(char *startup_cmd);
static void run_autostart(const char *cmd);
static void setcursor(struct wl_listener *listener, void *data);
static void setcursorshape(struct wl_listener *listener, void *data);
static void setfloating(Client *c, int floating);
static void setfullscreen(Client *c, int fullscreen);
static void setlayout(const Arg *arg);
static void setmfact(const Arg *arg);
static void setmon(Client *c, Monitor *m, uint32_t newtags);
static void setmonoff(struct wlr_output *wlr_output, int off);
static void setpsel(struct wl_listener *listener, void *data);
static void setsel(struct wl_listener *listener, void *data);
static void setup(void);
static void spawn(const Arg *arg);
static void zoom(const Arg *arg);
static void shiftview(const Arg *arg);
static void startdrag(struct wl_listener *listener, void *data);
static void tag(const Arg *arg);
static void tagfollow(const Arg *arg);
static void togglefullscreen(const Arg *arg);
static void focusmon(const Arg *arg);
static void tagmon(const Arg *arg);
static void tile(Monitor *m);
static void togglefloating(const Arg *arg);
static void togglefullscreen(const Arg *arg);
static void toggletag(const Arg *arg);
static void toggleview(const Arg *arg);
static void transactionapply(void);
static void transactioncheck(void *data);
static void transactioncommit(Client *c, int ready);
static void transactionschedule(void);
static int transactiontimeout(void *data);
static void unlocksession(struct wl_listener *listener, void *data);
static void unmaplayersurfacenotify(struct wl_listener *listener, void *data);
static void unmapnotify(struct wl_listener *listener, void *data);
static void updatemons(struct wl_listener *listener, void *data);
static void updatetitle(struct wl_listener *listener, void *data);
static void urgent(struct wl_listener *listener, void *data);
static void view(const Arg *arg);
static void virtualkeyboard(struct wl_listener *listener, void *data);
static void virtualpointer(struct wl_listener *listener, void *data);
static Monitor *xytomon(double x, double y);
static void xytonode(double x, double y, struct wlr_surface **psurface,
		Client **pc, LayerSurface **pl, double *nx, double *ny);
static void zoom(const Arg *arg);
static void output_configure_scene(struct wlr_scene_node *node, double scale);
static int in_shadow_ignore_list(const char *str);
static int client_decorated(Client *c);
// static int any_out_gaps(void);
static void update_client_decorations(Client *c);
static int64_t animation_now(void);
static void open_animation_start(Client *c);
static void open_animation_stop(Client *c);
static int animation_update(void);
static struct fx_corner_radii layer_corner_radii(const struct wlr_box *box,
	const struct wlr_box *output_box);

/* variables */
static pid_t child_pid = -1;
static int locked;
static Client *focused_client;
static struct wl_display *dpy;
/* blur_xray from config.h, but mutable: the decorations and the layer
 * arrangement re-apply it on every update, so a switch for the session (the
 * test channel's set_blur_xray) would be undone on the next update if they read
 * the constant. Set up in setup(). */
static int blur_xray_enabled;
/* open_animation from config.h, but mutable: the test channel sets it per
 * scenario, and a scenario that compares a window with and without one needs
 * both in the same run. 0 (the default) means no animation at all. */
static int open_animation_ms;
/* The clock the animations read, and whether the test channel has pinned it: a
 * pinned clock is what makes "half way through" a frame a scenario can capture
 * instead of however long the last command took. */
static bool animation_clock_pinned;
static int64_t animation_clock_ms;
/* How many windows are animating right now, for the frame stats */
static int animations_running;
static struct wl_event_loop *event_loop;
static struct wlr_backend *backend;
static struct wlr_scene *scene;
static struct wlr_scene_tree *layers[NUM_LAYERS];
static struct wlr_scene_tree *drag_icon;
/* Map from ZWLR_LAYER_SHELL_* constants to Lyr* enum */
static const int layermap[] = { LyrBg, LyrBottom, LyrTop, LyrOverlay };
static struct wlr_renderer *drw;
static struct wlr_allocator *alloc;
static struct wlr_compositor *compositor;
static struct wlr_session *session;

static struct wlr_xdg_shell *xdg_shell;
static struct wlr_xdg_activation_v1 *activation;
static struct wlr_xdg_decoration_manager_v1 *xdg_decoration_mgr;
static struct wl_list clients; /* tiling order */
static struct wl_list fstack;  /* focus order */
static struct wlr_idle_notifier_v1 *idle_notifier;
static struct wlr_idle_inhibit_manager_v1 *idle_inhibit_mgr;
static struct wlr_layer_shell_v1 *layer_shell;
static struct wlr_output_manager_v1 *output_mgr;
static struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard_mgr;
static struct wlr_virtual_pointer_manager_v1 *virtual_pointer_mgr;
static struct wlr_cursor_shape_manager_v1 *cursor_shape_mgr;
static struct wlr_output_power_manager_v1 *power_mgr;
static struct wlr_ext_foreign_toplevel_list_v1 *foreign_toplevel_list;
static struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1 *ext_foreign_toplevel_image_capture_source_manager_v1;

static struct wlr_pointer_constraints_v1 *pointer_constraints;
static struct wlr_relative_pointer_manager_v1 *relative_pointer_mgr;
static struct wlr_pointer_constraint_v1 *active_constraint;

static struct wlr_cursor *cursor;
static struct wlr_xcursor_manager *cursor_mgr;

static struct wlr_scene_rect *root_bg;
static struct wlr_session_lock_manager_v1 *session_lock_mgr;
static struct wlr_scene_rect *locked_bg;
static struct wlr_session_lock_v1 *cur_lock;

static struct wlr_seat *seat;
static KeyboardGroup *kb_group;
static unsigned int cursor_mode;
static Client *grabc;
static int grabcx, grabcy; /* client-relative */
static int grab_left, grab_top; /* which edges are grabbed (mouse resize) */
static int grab_x0, grab_y0; /* grab point */
static struct wlr_box grab_geom; /* geometry at grab time */

static struct wlr_output_layout *output_layout;
static struct wlr_box sgeom;
static struct wl_list mons;
static Monitor *selmon;
static int consumed[KEY_MAX + 1];

/* Transactions: the scene graph is updated only once all visible clients have
 * committed buffers with their new size, or after TRANSACTION_TIMEOUT ms */
#define TRANSACTION_TIMEOUT 100
static struct wl_event_source *transaction_idle;
static struct wl_event_source *transaction_timer;
static int transaction_waiting;
static struct wl_array ghosts; /* struct wlr_scene_node *, unmapped clients */
static struct wl_array offmons; /* char *, names of outputs turned off by clients */

static void test_control_init(struct wl_display *dpy);
/* tells the control channel that a new client appeared (see spawn_client) */
static void test_client_created(Client *c);
static void test_layer_created(struct wlr_surface *surface);
/* move/resize from the control channel are ACKed only after applygeom() */
static void test_geom_applied(Client *c);
static void test_geom_aborted(Client *c);

/* counter for the client identifiers (test-harness) */
static int test_client_id_counter;

/* global event handlers */
static struct wl_listener backend_destroy = {.notify = destroybackend};
static struct wl_listener cursor_axis = {.notify = axisnotify};
static struct wl_listener cursor_button = {.notify = buttonpress};
static struct wl_listener cursor_frame = {.notify = cursorframe};
static struct wl_listener cursor_motion = {.notify = motionrelative};
static struct wl_listener cursor_motion_absolute = {.notify = motionabsolute};
static struct wl_listener gpu_reset = {.notify = gpureset};
static struct wl_listener layout_change = {.notify = updatemons};
static struct wl_listener new_idle_inhibitor = {.notify = createidleinhibitor};
static struct wl_listener new_input_device = {.notify = inputdevice};
static struct wl_listener new_virtual_keyboard = {.notify = virtualkeyboard};
static struct wl_listener new_virtual_pointer = {.notify = virtualpointer};
static struct wl_listener new_pointer_constraint = {.notify = createpointerconstraint};
static struct wl_listener new_output = {.notify = createmon};
static struct wl_listener new_xdg_toplevel = {.notify = createnotify};
static struct wl_listener new_xdg_popup = {.notify = createpopup};
static struct wl_listener new_xdg_decoration = {.notify = createdecoration};
static struct wl_listener new_layer_surface = {.notify = createlayersurface};
static struct wl_listener output_mgr_apply = {.notify = outputmgrapply};
static struct wl_listener output_mgr_test = {.notify = outputmgrtest};
static struct wl_listener output_power_mgr_set_mode = {.notify = powermgrsetmode};
static struct wl_listener request_activate = {.notify = urgent};
static struct wl_listener request_cursor = {.notify = setcursor};
static struct wl_listener request_set_psel = {.notify = setpsel};
static struct wl_listener request_set_sel = {.notify = setsel};
static struct wl_listener request_set_cursor_shape = {.notify = setcursorshape};
static struct wl_listener request_start_drag = {.notify = requeststartdrag};
static struct wl_listener start_drag = {.notify = startdrag};
static struct wl_listener drag_destroy = {.notify = destroydrag};
static struct wl_listener new_session_lock = {.notify = locksession};
static struct wl_listener new_foreign_toplevel_capture_request = {.notify = capturerequest};

#ifdef XWAYLAND
static void activatex11(struct wl_listener *listener, void *data);
static void associatex11(struct wl_listener *listener, void *data);
static void commitx11(struct wl_listener *listener, void *data);
static void configurex11(struct wl_listener *listener, void *data);
static void createnotifyx11(struct wl_listener *listener, void *data);
static void dissociatex11(struct wl_listener *listener, void *data);
static void setgeometryx11(struct wl_listener *listener, void *data);
static void sethints(struct wl_listener *listener, void *data);
static void xwaylandready(struct wl_listener *listener, void *data);
static struct wl_listener new_xwayland_surface = {.notify = createnotifyx11};
static struct wl_listener xwayland_ready = {.notify = xwaylandready};
static struct wlr_xwayland *xwayland;
#endif

/* configuration, allows nested code to access above variables */
#include "config.h"

/* pids of the autostart processes, killed when dwl exits */
static pid_t autostart_pids[LENGTH(autostart)];
static int autostart_pid_count = 0;

/* attempt to encapsulate suck into one file */
#include "client.h"

#include "ime.h"

struct Pertag {
	unsigned int curtag, prevtag; /* current and previous tag */
	int nmasters[TAGCOUNT + 1]; /* number of windows in master area */
	float mfacts[TAGCOUNT + 1]; /* mfacts per tag */
	unsigned int sellts[TAGCOUNT + 1]; /* selected layouts */
	const Layout *ltidxs[TAGCOUNT + 1][2]; /* matrix of tags and layouts indexes  */
};

/* function implementations */
void
applybounds(Client *c, struct wlr_box *bbox)
{
	/* set minimum client size to 1 */
	c->geom.width = MAX(1 + 2 * (int)c->bw, c->geom.width);
	c->geom.height = MAX(1 + 2 * (int)c->bw, c->geom.height);

	if (!c->isfullscreen) {
		struct wlr_box min = {0}, max = {0};
		client_get_size_hints(c, &max, &min);
		c->geom.width = MAX(min.width + 2 * (int)c->bw, c->geom.width);
		c->geom.height = MAX(min.height + 2 * (int)c->bw, c->geom.height);
		/* Some clients set their max size to INT_MAX, which does not violate the
		 * protocol but it's unnecessary, as they can set their max size to zero. */
		if (max.width > 0 && 2 * (int)c->bw <= INT_MAX - max.width) /* Checks for overflow */
			c->geom.width = MIN(max.width + 2 * (int)c->bw, c->geom.width);
		if (max.height > 0 && 2 * (int)c->bw <= INT_MAX - max.height) /* Checks for overflow */
			c->geom.height = MIN(max.height + 2 * (int)c->bw, c->geom.height);
	}

	if (c->geom.x >= bbox->x + bbox->width)
		c->geom.x = bbox->x + bbox->width - c->geom.width;
	if (c->geom.y >= bbox->y + bbox->height)
		c->geom.y = bbox->y + bbox->height - c->geom.height;
	if (c->geom.x + c->geom.width <= bbox->x)
		c->geom.x = bbox->x;
	if (c->geom.y + c->geom.height <= bbox->y)
		c->geom.y = bbox->y;
}

void
applygeom(Client *c)
{
	struct wlr_box clip;
	Client *p = client_get_parent(c);

	/* We move all floating clients to LyrTile while in floating layout
	 * to avoid "real" floating clients be always on top */
	wlr_scene_node_reparent(&c->scene->node, layers[c->isfullscreen
			|| (p && p->isfullscreen) ? LyrFS
			: c->isfloating && c->mon->lt[c->mon->sellt]->arrange ? LyrFloat
			: LyrTile]);

	c->current = c->geom;
	if (c->snapshot) {
		wlr_scene_node_destroy(c->snapshot);
		c->snapshot = NULL;
		wlr_scene_node_set_enabled(&c->scene_surface->node, 1);
	}

	/* Update scene-graph, including borders. The border, the shadow and the
	 * blur are the client's decoration, which places its own tree from the
	 * window's box (update_client_decorations below); an unmanaged client has
	 * no decoration and is placed here. */
	if (c->decor == NULL)
		wlr_scene_node_set_position(&c->scene->node, c->geom.x, c->geom.y);
	wlr_scene_node_set_position(&c->scene_surface->node, c->bw, c->bw);

	client_get_clip(c, &clip);
	wlr_scene_subsurface_tree_set_clip(&c->scene_surface->node, &clip);
	wlr_scene_subsurface_tree_set_clip(&c->image_capture_tree->node, &clip);

	/* Rounded border, shadow, inner radius and blur follow the geometry: the
	 * transaction applies them together with the buffer that matches it */
	update_client_decorations(c);

	/* Popups (menus, tooltips) have their geometry computed only
	 * once, on their first commit: `commitpopup` calls unconstrain relative to
	 * the window's position at that time. When the window moves afterwards —
	 * `move`, a rearrangement, another monitor — the popup keeps its relative
	 * position and can go off-screen, because nobody recomputes it.
	 * It is recomputed here, with exactly the box from commitpopup; a submenu has
	 * its own rules, but the same box (coordinates are converted internally
	 * relative to the root surface). */
	if (c->surface.xdg) {
		struct wlr_box box = c->mon->w;
		struct wlr_xdg_popup *popup;

		box.x -= c->geom.x - c->surface.xdg->geometry.x;
		box.y -= c->geom.y - c->surface.xdg->geometry.y;
		wl_list_for_each(popup, &c->surface.xdg->popups, link)
			wlr_xdg_popup_unconstrain_from_box(popup, &box);
	}

	/* A `move`/`resize` from the control channel waits for exactly this moment
	 * (the geometry is in the scene), not just the configure sent by resize(). */
	test_geom_applied(c);
}

void
applyrules(Client *c)
{
	/* rule matching */
	const char *appid, *title;
	uint32_t newtags = 0;
	int i, n;
	const Rule *r;
	Client *cc;
	/* Keep the current monitor when the rules are re-applied after a late
	 * title: only a rule naming a monitor should move the client, otherwise
	 * it would jump to whichever monitor is focused. On a fresh client
	 * c->mon is NULL, so the original selmon behavior is preserved. */
	Monitor *mon = c->mon ? c->mon : selmon, *m;

	appid = client_get_appid(c);
	title = client_get_title(c);

	for (r = rules; r < END(rules); r++) {
		if ((!r->title || strstr(title, r->title))
				&& (!r->id || strstr(appid, r->id))) {
			/* instance >= 0: apply only to the n-th live client matching
			 * the same id/title (rules are applied once, at creation) */
			if (r->instance >= 0) {
				n = 0;
				wl_list_for_each(cc, &clients, link) {
					if (cc != c
							&& (!r->title || strstr(client_get_title(cc), r->title))
							&& (!r->id || strstr(client_get_appid(cc), r->id)))
						n++;
				}
				if (n != r->instance)
					continue;
			}
			if (r->title)
				c->rules_pending = 0; /* title was already good, nothing left to wait for */
			c->isfloating = r->isfloating;
			newtags |= r->tags;
			i = 0;
			wl_list_for_each(m, &mons, link) {
				if (r->monitor >= 0 && r->monitor == i++)
					mon = m;
			}
		}
	}

	c->isfloating |= client_is_float_type(c);
	setmon(c, mon, newtags);
}

void
arrange(Monitor *m)
{
	Client *c;

	if (!m->wlr_output->enabled)
		return;

	wl_list_for_each(c, &clients, link) {
		if (c->mon == m)
			client_set_suspended(c, !VISIBLEON(c, m)
					&& (!c->image_capture_source
					|| wl_list_empty(&c->image_capture_source->resources)));
	}

	/* The pre-rendered backdrop blur has no geometry of its own to keep in
	 * sync, so it can be enabled right away */
	if (blur) {
		wlr_scene_node_set_enabled(&m->blur_layer->node, 1);
	}

	strncpy(m->ltsymbol, m->lt[m->sellt]->symbol, LENGTH(m->ltsymbol));

	if (m->lt[m->sellt]->arrange)
		m->lt[m->sellt]->arrange(m);

	/* The scene graph (and with it the decorations, see applygeom()) is
	 * updated by the transaction, not here */
	transactionschedule();
}

void
arrangelayer(Monitor *m, struct wl_list *list, struct wlr_box *usable_area, int exclusive)
{
	LayerSurface *l;
	struct wlr_box full_area = m->m;

	wl_list_for_each(l, list, link) {
		struct wlr_layer_surface_v1 *layer_surface = l->layer_surface;
		int surf_w, surf_h;

		if (!layer_surface->initialized)
			continue;

		if (exclusive != (layer_surface->current.exclusive_zone > 0))
			continue;

		wlr_scene_layer_surface_v1_configure(l->scene_layer, &full_area, usable_area);
		wlr_scene_node_set_position(&l->popups->node, l->scene->node.x, l->scene->node.y);

		surf_w = layer_surface->surface->current.width;
		surf_h = layer_surface->surface->current.height;

		if (l->blur) {
			wlr_scene_node_set_position(&l->blur->node, 0, 0);
			wlr_scene_blur_set_size(l->blur, surf_w, surf_h);
			wlr_scene_blur_set_should_only_blur_bottom_layer(l->blur, blur_xray_enabled);
		}

		if (l->shadow && surf_w > 0 && surf_h > 0) {
			/* Same geometry as a client's shadow (update_client_decorations):
			 * the box around the surface, plus a clipped region carving the
			 * surface itself out. Both take the surface's per-corner radii from
			 * layer_corner_radii(): the shadow rounds the corners the buffer
			 * rounds and never fills one that its rounding leaves open. The node
			 * is a child of l->scene, so everything is expressed relative to the
			 * surface's box. */
			struct wlr_box surf = {
				.x = l->scene->node.x, .y = l->scene->node.y,
				.width = surf_w, .height = surf_h,
			};
			struct fx_corner_radii corners = layer_corner_radii(&surf, &m->m);
			int sigma = (int)round(shadow_blur_sigma);
			struct wlr_box box = {
				.x = surf.x - sigma, .y = surf.y - sigma,
				.width = surf.width + sigma * 2,
				.height = surf.height + sigma * 2,
			};
			/* Not clipped to the monitor, for the same reason as a client's
			 * shadow: the scene is shared, and each output draws its share of
			 * the ring, so cutting it here only leaves a shadowless seam */
			wlr_scene_node_set_position(&l->shadow->node,
					box.x - surf.x, box.y - surf.y);
			wlr_scene_shadow_set_size(l->shadow, box.width, box.height);
			wlr_scene_shadow_set_corner_radii(l->shadow, corners);
			wlr_scene_shadow_set_clipped_region(l->shadow,
					(struct clipped_region) {
						.area = { surf.x - box.x, surf.y - box.y,
								surf.width, surf.height },
						.corners = corners,
					});
		}
	}
}

void
arrangelayers(Monitor *m)
{
	int i;
	struct wlr_box usable_area = m->m;
	LayerSurface *l;
	uint32_t layers_above_shell[] = {
		ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
		ZWLR_LAYER_SHELL_V1_LAYER_TOP,
	};
	if (!m->wlr_output->enabled)
		return;

	/* Arrange exclusive surfaces from top->bottom */
	for (i = 3; i >= 0; i--)
		arrangelayer(m, &m->layers[i], &usable_area, 1);

	if (!wlr_box_equal(&usable_area, &m->w)) {
		m->w = usable_area;
		arrange(m);
	}

	/* Arrange non-exclusive surfaces from top->bottom */
	for (i = 3; i >= 0; i--)
		arrangelayer(m, &m->layers[i], &usable_area, 0);

	/* Find topmost keyboard interactive layer that has indicated it wants
	 * exclusive access to the keyboard, if such a layer exists */
	for (i = 0; i < (int)LENGTH(layers_above_shell); i++) {
		wl_list_for_each_reverse(l, &m->layers[layers_above_shell[i]], link) {
			if (locked ||
					l->layer_surface->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE ||
					!l->mapped)
				continue;
			focusclient(NULL, l, 0);
			return;
		}
	}
}

void
axisnotify(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits an axis event,
	 * for example when you move the scroll wheel. */
	struct wlr_pointer_axis_event *event = data;
	const Axis *a;
	unsigned int adir;
	struct wlr_keyboard *keyboard;
	uint32_t mods;

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	if (!locked) {
		if (event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL)
			adir = event->delta > 0 ? AxisDown : AxisUp;
		else
			adir = event->delta > 0 ? AxisRight : AxisLeft;
		keyboard = wlr_seat_get_keyboard(seat);
		mods = keyboard ? wlr_keyboard_get_modifiers(keyboard) : 0;
		for (a = axes; a < END(axes); a++) {
			if (CLEANMASK(mods) == CLEANMASK(a->mod) && adir == a->dir && a->func) {
				a->func(&a->arg);
				return;
			}
		}
	}

	/* Notify the client with pointer focus of the axis event. */
	wlr_seat_pointer_notify_axis(seat,
			event->time_msec, event->orientation, event->delta,
			event->delta_discrete, event->source, event->relative_direction);
}

void
beginmove(Client *c)
{
	grabc = c;
	cursor_mode = CurMove;
	grabcx = (int)round(cursor->x) - c->geom.x;
	grabcy = (int)round(cursor->y) - c->geom.y;
	wlr_cursor_set_xcursor(cursor, cursor_mgr, "all-scroll");
}

void
buttonpress(struct wl_listener *listener, void *data)
{
	struct wlr_pointer_button_event *event = data;
	struct wlr_keyboard *keyboard;
	uint32_t mods;
	Client *c = NULL;
	LayerSurface *l = NULL;
	const Button *b;

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	switch (event->state) {
	case WL_POINTER_BUTTON_STATE_PRESSED:
		cursor_mode = CurPressed;
		selmon = xytomon(cursor->x, cursor->y);
		if (locked)
			break;

		/* Change focus if the button was _pressed_ over a client
		   or a layer surface with on-demand keyboard interactivity.
		   Skip this while a client holds a pointer grab (an XDG popup such
		   as a Firefox menu, or a drag): the button event is forwarded
		   through that grab below, so the grabbing client - which may have
		   "disable popup auto-hide" - decides whether to dismiss its own
		   popup, instead of us destroying it behind its back. */
		if (seat->pointer_state.grab == seat->pointer_state.default_grab) {
			xytonode(cursor->x, cursor->y, NULL, &c, &l, NULL, NULL);
			if (c && (!client_is_unmanaged(c) || client_wants_focus(c))) {
				focusclient(c, NULL, 1);
			} else if (l && l->layer_surface->current.keyboard_interactive) {
				focusclient(NULL, l, 0);
			}
		}

		keyboard = wlr_seat_get_keyboard(seat);
		mods = keyboard ? wlr_keyboard_get_modifiers(keyboard) : 0;
		for (b = buttons; b < END(buttons); b++) {
			if (CLEANMASK(mods) == CLEANMASK(b->mod) &&
					event->button == b->button && b->func) {
				b->func(&b->arg);
				return;
			}
		}
		break;
	case WL_POINTER_BUTTON_STATE_RELEASED:
		/* If you released any buttons, we exit interactive move/resize mode. */
		if (!locked && cursor_mode != CurNormal && cursor_mode != CurPressed) {
			cursor_mode = CurNormal;
			wlr_seat_pointer_notify_button(seat, event->time_msec, event->button, event->state);
			/* Update the cursor */
			wlr_seat_pointer_clear_focus(seat);
			motionnotify(0, NULL, 0, 0, 0, 0);
			/* Drop the window off on its new monitor */
			selmon = xytomon(cursor->x, cursor->y);
			setmon(grabc, selmon, 0);
			grabc = NULL;
			return;
		}
		cursor_mode = CurNormal;
		break;
	}
	/* If the event wasn't handled by the compositor, notify the client with
	 * pointer focus that a button press has occurred */
	wlr_seat_pointer_notify_button(seat,
			event->time_msec, event->button, event->state);
}

void
capturerequest(struct wl_listener *listener, void *data)
{
	struct wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_event *request = data;
	Client *view = request->toplevel_handle->data;

	if (!view->image_capture_source) {
		// 1.0: the picture the window has on screen, which is what a screenshot
		// of a window is for. The scale is the recorder's business — a wlroots
		// source takes it at creation — and dwl has no line for it
		view->image_capture_source = wlr_ext_image_capture_source_v1_create_with_scene_node(
				&view->image_capture_scene->tree.node, event_loop, alloc, drw,
				1.0);
		if (!view->image_capture_source)
			return;
	}

	wlr_ext_foreign_toplevel_image_capture_source_manager_v1_request_accept(
		request, view->image_capture_source);

	client_set_suspended(view, 0);
}

void
chvt(const Arg *arg)
{
	wlr_session_change_vt(session, arg->ui);
}

void
checkidleinhibitor(struct wlr_surface *exclude)
{
	int inhibited = 0, unused_lx, unused_ly;
	struct wlr_idle_inhibitor_v1 *inhibitor;
	wl_list_for_each(inhibitor, &idle_inhibit_mgr->inhibitors, link) {
		struct wlr_surface *surface;
		struct wlr_scene_tree *tree;

		/* wlroots can store a NULL surface for an inhibitor created for a
		 * surface whose resource is already gone */
		if (inhibitor->surface == NULL) {
			continue;
		}
		surface = wlr_surface_get_root_surface(inhibitor->surface);
		tree = surface->data;
		if (exclude != surface && (bypass_surface_visibility || (!tree
				|| wlr_scene_node_coords(&tree->node, &unused_lx, &unused_ly)))) {
			inhibited = 1;
			break;
		}
	}

	wlr_idle_notifier_v1_set_inhibited(idle_notifier, inhibited);
}

void
cleanup(void)
{
	char **name;
	int i;
	cleanuplisteners();
#ifdef XWAYLAND
	wlr_xwayland_destroy(xwayland);
	xwayland = NULL;
#endif
	wl_display_destroy_clients(dpy);
	for (i = 0; i < autostart_pid_count; i++)
		if (autostart_pids[i] > 0) {
			kill(-autostart_pids[i], SIGTERM);
			waitpid(autostart_pids[i], NULL, 0);
		}
	if (child_pid > 0) {
		kill(-child_pid, SIGTERM);
		waitpid(child_pid, NULL, 0);
	}
	wlr_xcursor_manager_destroy(cursor_mgr);

	destroykeyboardgroup(&kb_group->destroy, NULL);

	input_method_relay_finish(input_method_relay);
	input_method_relay = NULL;

	/* If it's not destroyed manually, it will cause a use-after-free of wlr_seat.
	 * Destroy it until it's fixed on the wlroots side */
	if (backend)
		wlr_backend_destroy(backend);

	if (transaction_idle)
		wl_event_source_remove(transaction_idle);
	wl_event_source_remove(transaction_timer);
	wl_array_release(&ghosts);
	wl_array_for_each(name, &offmons)
		free(*name);
	wl_array_release(&offmons);

	wl_display_destroy(dpy);
	/* Destroy after the wayland display (when the monitors are already destroyed)
	   to avoid destroying them with an invalid scene output. */
	wlr_scene_node_destroy(&scene->tree.node);
}

void
cleanupmon(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, destroy);
	LayerSurface *l, *tmp;
	struct wlr_virtual_pointer_v1 *pointer;
	size_t i;

	/* wlr_cursor doesn't forget the output of the devices mapped to it */
	wl_list_for_each(pointer, &virtual_pointer_mgr->virtual_pointers, link) {
		if (pointer->pointer.base.data == m->wlr_output)
			wlr_cursor_map_input_to_output(cursor, &pointer->pointer.base, NULL);
	}

	/* Destroy the scene output first: a client that the layer surfaces
	 * destroyed below uncover would be sent wl_surface.enter for it */
	wlr_scene_output_destroy(m->scene_output);

	/* m->layers[i] are intentionally not unlinked */
	for (i = 0; i < LENGTH(m->layers); i++) {
		wl_list_for_each_safe(l, tmp, &m->layers[i], link)
			wlr_layer_surface_v1_destroy(l->layer_surface);
	}

	wl_list_remove(&m->destroy.link);
	wl_list_remove(&m->frame.link);
	wl_list_remove(&m->link);
	wl_list_remove(&m->request_state.link);
	if (m->lock_surface)
		destroylocksurface(&m->destroy_lock_surface, NULL);
	m->wlr_output->data = NULL;
	wlr_output_layout_remove(output_layout, m->wlr_output);

	free(m->pertag);
	closemon(m);
	wlr_scene_node_destroy(&m->fullscreen_bg->node);

	if (blur) {
		wlr_scene_node_destroy(&m->blur_layer->node);
	}

	free(m);
}

void
cleanuplisteners(void)
{
	wl_list_remove(&cursor_axis.link);
	wl_list_remove(&cursor_button.link);
	wl_list_remove(&cursor_frame.link);
	wl_list_remove(&cursor_motion.link);
	wl_list_remove(&cursor_motion_absolute.link);
	wl_list_remove(&gpu_reset.link);
	wl_list_remove(&new_idle_inhibitor.link);
	wl_list_remove(&layout_change.link);
	wl_list_remove(&new_input_device.link);
	wl_list_remove(&backend_destroy.link);
	wl_list_remove(&new_virtual_keyboard.link);
	wl_list_remove(&new_virtual_pointer.link);
	wl_list_remove(&new_pointer_constraint.link);
	wl_list_remove(&new_output.link);
	wl_list_remove(&new_xdg_toplevel.link);
	wl_list_remove(&new_xdg_decoration.link);
	wl_list_remove(&new_xdg_popup.link);
	wl_list_remove(&new_layer_surface.link);
	wl_list_remove(&output_mgr_apply.link);
	wl_list_remove(&output_mgr_test.link);
	wl_list_remove(&output_power_mgr_set_mode.link);
	wl_list_remove(&request_activate.link);
	wl_list_remove(&request_cursor.link);
	wl_list_remove(&request_set_psel.link);
	wl_list_remove(&request_set_sel.link);
	wl_list_remove(&request_set_cursor_shape.link);
	wl_list_remove(&request_start_drag.link);
	wl_list_remove(&start_drag.link);
	wl_list_remove(&new_session_lock.link);
	wl_list_remove(&new_foreign_toplevel_capture_request.link);
#ifdef XWAYLAND
	if (xwayland) {
		wl_list_remove(&new_xwayland_surface.link);
		wl_list_remove(&xwayland_ready.link);
	}
#endif
}

void
closemon(Monitor *m)
{
	/* update selmon if needed and
	 * move closed monitor's clients to the focused one */
	Client *c;
	Monitor *o;
	if (m == selmon || wl_list_empty(&mons)) {
		selmon = NULL;
		wl_list_for_each(o, &mons, link) {
			/* don't switch to disabled mons */
			if (o->wlr_output->enabled) {
				selmon = o;
				break;
			}
		}
	}

	wl_list_for_each(c, &clients, link) {
		if (c->mon == m)
			setmon(c, selmon, c->tags);
	}
	focusclient(focustop(selmon), NULL, 1);
	printstatus();
}

/* The optimized blur caches the blurred backdrop of an output. Whenever the
 * backdrop changes (a wallpaper commits, unmaps or goes away) the cache has to
 * be invalidated, otherwise the blur keeps showing the old backdrop - the
 * wallpaper's death would leave its colors behind in every window.
 *
 * The monitor is taken from the layer surface's output, not from l->mon: the
 * latter can be stale (the monitor may already be gone) at destroy time. */
static void
mark_optimized_blur_dirty(struct wlr_layer_surface_v1 *layer_surface)
{
	Monitor *mon;

	if (!blur || !layer_surface || !layer_surface->output) {
		return;
	}

	mon = layer_surface->output->data;
	if (!mon) {
		return;
	}

	if (layer_surface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND ||
			layer_surface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM) {
		wlr_scene_optimized_blur_mark_dirty(mon->blur_layer);
	}
}

void
commitlayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, surface_commit);
	struct wlr_layer_surface_v1 *layer_surface = l->layer_surface;
	struct wlr_scene_tree *scene_layer = layers[layermap[layer_surface->current.layer]];
	struct wlr_layer_surface_v1_state old_state;

	if (l->layer_surface->initial_commit) {
		client_set_scale(layer_surface->surface, l->mon->wlr_output->scale);

		/* Temporarily set the layer's current state to pending
		 * so that we can easily arrange it */
		old_state = l->layer_surface->current;
		l->layer_surface->current = l->layer_surface->pending;
		arrangelayers(l->mon);
		l->layer_surface->current = old_state;
		return;
	}

	if (layer_surface->current.committed == 0 && l->mapped == layer_surface->surface->mapped)
		return;
	l->mapped = layer_surface->surface->mapped;
	wlr_scene_node_set_enabled(&l->scene->node, l->mapped);

	if (blur) {
		// Rerender the optimized blur on change
		struct wlr_layer_surface_v1 *wlr_layer_surface = l->layer_surface;
		mark_optimized_blur_dirty(wlr_layer_surface);
	}

	if (scene_layer != l->scene->node.parent) {
		wlr_scene_node_reparent(&l->scene->node, scene_layer);
		wl_list_remove(&l->link);
		wl_list_insert(&l->mon->layers[layer_surface->current.layer], &l->link);
		wlr_scene_node_reparent(&l->popups->node, (layer_surface->current.layer
				< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer));
	}

	arrangelayers(l->mon);
	/* A layer surface that no longer wants the keyboard gives it back */
	if (layer_surface->surface == seat->keyboard_state.focused_surface
			&& !layer_surface->current.keyboard_interactive)
		focusclient(focustop(selmon), NULL, 1);
	/* Give pointer focus to a surface mapped under the cursor without waiting
	 * for the cursor to move, once the scene graph has handled this commit */
	wl_event_loop_add_idle(event_loop, refocuspointer, NULL);
}

void
commitlocksurface(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, commit_lock_surface);

	if (!m->lock_surface->surface->mapped)
		return;

	wl_list_remove(&m->commit_lock_surface.link);
	wl_list_init(&m->commit_lock_surface.link);

	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
commitnotify(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, commit);
	struct wlr_box bounds;

	if (c->surface.xdg->initial_commit) {
		/*
		 * Get the monitor this client will be rendered on
		 * Note that if the user set a rule in which the client is placed on
		 * a different monitor based on its title, this will likely select
		 * a wrong monitor.
		 */
		applyrules(c);
		if (c->mon) {
			client_set_scale(client_surface(c), c->mon->wlr_output->scale);
		}
		setmon(c, NULL, 0); /* Make sure to reapply rules in mapnotify() */

		wlr_xdg_toplevel_set_wm_capabilities(c->surface.xdg->toplevel,
				WLR_XDG_TOPLEVEL_WM_CAPABILITIES_FULLSCREEN);
		if (c->decoration)
			requestdecorationmode(&c->set_decoration_mode, c->decoration);
		wlr_xdg_toplevel_set_size(c->surface.xdg->toplevel, 0, 0);
		if (!c->isfloating)
			client_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT |
					WLR_EDGE_RIGHT);
		return;
	}

	/* The transaction showed this client before it had drawn at its new
	 * size, so what is under the cursor changes now: look again, once the
	 * scene graph has handled this commit */
	if (c->late_serial && c->surface.xdg->current.configure_serial >= c->late_serial) {
		c->late_serial = 0;
		wl_event_loop_add_idle(event_loop, refocuspointer, NULL);
	}

	/* The transaction decides whether this buffer is the size we asked for;
	 * it has to see every commit, the subscription can't be skipped */
	transactioncommit(c, c->resize_serial && c->surface.xdg->current.configure_serial
			>= c->resize_serial);

	/* resize() rebuilds the window decorations (blur/shadow/corner radius)
	 * through update_client_decorations(), so unlike upstream we don't run it
	 * on every surface commit (frame commits: cursor blink, animations,
	 * scrolling would pay that cost for nothing, plus the configure and ack
	 * that client_set_size() sends each time). Call it when it would actually
	 * change something: the size the client committed is not the one we
	 * configured it with, or the size hints it reports now would be clamped
	 * by applysizehints() (upstream re-applied them on every commit through
	 * applybounds(), a client may update its min/max hints without resizing). */
	bounds = c->geom;
	applysizehints(c, &bounds);
	if ((int32_t)(c->geom.width - 2 * c->bw) != c->surface.xdg->toplevel->current.width
			|| (int32_t)(c->geom.height - 2 * c->bw) != c->surface.xdg->toplevel->current.height
			|| bounds.width != c->geom.width || bounds.height != c->geom.height)
		resize(c, c->geom, (c->isfloating && !c->isfullscreen));
}

/* The surface commit of a popup. wlroots no longer sends the surface through the event
 * data (482d6e53 "set wl_signal data to NULL when unused"), so
 * the popup is kept in the listener struct itself: with data == NULL, the first
 * version of the handler crashed on a popup's first commit. The listeners'
 * undo lives in the xdg_surface destroy. */
struct PopupCommit {
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wlr_xdg_surface *base;
};

static void
destroypopupcommit(struct wl_listener *listener, void *data)
{
	struct PopupCommit *pc = wl_container_of(listener, pc, destroy);

	wl_list_remove(&pc->commit.link);
	wl_list_remove(&pc->destroy.link);
	free(pc);
}

void
commitpopup(struct wl_listener *listener, void *data)
{
	struct PopupCommit *pc = wl_container_of(listener, pc, commit);
	struct wlr_xdg_surface *base = pc->base;
	struct wlr_xdg_popup *popup = base->popup;
	LayerSurface *l = NULL;
	Client *c = NULL;
	struct wlr_box box;
	int type = -1;

	/* the popup may have already been destroyed, and the xdg_surface role
	 * cleared, before a later commit of the surface */
	if (popup == NULL || !base->initial_commit)
		return;

	type = toplevel_from_wlr_surface(popup->base->surface, &c, &l);
	if (!popup->parent || type < 0)
		return;
	/* The parent has no scene tree until it is mapped (a toplevel) or has
	 * made its initial commit (a popup) */
	if (!popup->parent->data || (l && !l->mon) || (c && !c->mon)) {
		wlr_xdg_popup_destroy(popup);
		return;
	}
	popup->base->surface->data = wlr_scene_xdg_surface_create(
			popup->parent->data, popup->base);
	box = type == LayerShell ? l->mon->m : c->mon->w;
	box.x -= (type == LayerShell ? l->scene->node.x : c->geom.x - c->surface.xdg->geometry.x);
	box.y -= (type == LayerShell ? l->scene->node.y : c->geom.y - c->surface.xdg->geometry.y);
	wlr_xdg_popup_unconstrain_from_box(popup, &box);


	/* A blur behind the popup, when the parent window (or layer surface) has
	 * one: the node is a child of the popup scene tree, below its content, so
	 * it samples whatever is rendered behind the menu/tooltip. Its size follows
	 * the popup's geometry in output_configure_scene, which also deliberately
	 * leaves it unmasked (see there why). The pointer is stashed in
	 * popup->base->data (unused for popups). */
	if (blur && ((c && c->decor) || (l && l->blur))) {
		struct wlr_scene_blur *pblur = wlr_scene_blur_create(
				popup->base->surface->data, 0, 0);
		wlr_scene_node_lower_to_bottom(&pblur->node);
		wlr_scene_blur_set_should_only_blur_bottom_layer(pblur, 0);
		/* Round the blurred backdrop so it follows the rounded corners the
		 * client draws on the menu/tooltip, matching the corner radius used
		 * for the windows' own blur (see update_client_decorations). */
		wlr_scene_blur_set_corner_radius(pblur, corner_radius);
		popup->base->data = pblur;
	}

	/* Only the initial commit needs these listeners: the popup is set up, and
	 * both go away with it */
	wl_list_remove(&pc->commit.link);
	wl_list_remove(&pc->destroy.link);
	free(pc);
}

void
createdecoration(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_toplevel_decoration_v1 *deco = data;
	Client *c = deco->toplevel->base->data;
	c->decoration = deco;

	LISTEN(&deco->events.request_mode, &c->set_decoration_mode, requestdecorationmode);
	LISTEN(&deco->events.destroy, &c->destroy_decoration, destroydecoration);

	requestdecorationmode(&c->set_decoration_mode, deco);
}

/* Keeps the inhibitor's surface with the listener: wlroots >= 0.21 emits
 * NULL as the destroy signal data, so the surface cannot be taken from `data`. */
struct IdleInhibitor {
	struct wl_listener listener;
	struct wlr_surface *surface;
};

void
createidleinhibitor(struct wl_listener *listener, void *data)
{
	struct wlr_idle_inhibitor_v1 *idle_inhibitor = data;
	struct IdleInhibitor *idle = ecalloc(1, sizeof(*idle));
	if (!idle) {
		return;
	}

	idle->surface = idle_inhibitor->surface;
	idle->listener.notify = destroyidleinhibitor;
	wl_signal_add(&idle_inhibitor->events.destroy, &idle->listener);

	checkidleinhibitor(NULL);
}

void
createkeyboard(struct wlr_keyboard *keyboard)
{
	/* Set the keymap to match the group keymap */
	wlr_keyboard_set_keymap(keyboard, kb_group->wlr_group->keyboard.keymap);

	/* Add the new keyboard to the group */
	wlr_keyboard_group_add_keyboard(kb_group->wlr_group, keyboard);
}

KeyboardGroup *
createkeyboardgroup(void)
{
	KeyboardGroup *group = ecalloc(1, sizeof(*group));
	struct xkb_context *context;
	struct xkb_keymap *keymap;

	group->wlr_group = wlr_keyboard_group_create();
	group->wlr_group->data = group;

	/* Prepare an XKB keymap and assign it to the keyboard group. */
	context = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	if (!(keymap = xkb_keymap_new_from_names(context, &xkb_rules,
				XKB_KEYMAP_COMPILE_NO_FLAGS)))
		die("failed to compile keymap");

	wlr_keyboard_set_keymap(&group->wlr_group->keyboard, keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);

	wlr_keyboard_set_repeat_info(&group->wlr_group->keyboard, repeat_rate, repeat_delay);

	/* Set up listeners for keyboard events */
	LISTEN(&group->wlr_group->keyboard.events.key, &group->key, keypress);
	LISTEN(&group->wlr_group->keyboard.events.modifiers, &group->modifiers, keypressmod);

	group->key_repeat_source = wl_event_loop_add_timer(event_loop, keyrepeat, group);

	/* A seat can only have one keyboard, but this is a limitation of the
	 * Wayland protocol - not wlroots. We assign all connected keyboards to the
	 * same wlr_keyboard_group, which provides a single wlr_keyboard interface for
	 * all of them. Set this combined wlr_keyboard as the seat keyboard.
	 */
	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	return group;
}

void
createlayersurface(struct wl_listener *listener, void *data)
{
	struct wlr_layer_surface_v1 *layer_surface = data;
	LayerSurface *l;
	struct wlr_surface *surface = layer_surface->surface;
	struct wlr_scene_tree *scene_layer = layers[layermap[layer_surface->pending.layer]];

	if (!layer_surface->output
			&& !(layer_surface->output = selmon ? selmon->wlr_output : NULL)) {
		wlr_layer_surface_v1_destroy(layer_surface);
		return;
	}

	l = layer_surface->data = ecalloc(1, sizeof(*l));
	l->type = LayerShell;
	LISTEN(&surface->events.commit, &l->surface_commit, commitlayersurfacenotify);
	LISTEN(&surface->events.unmap, &l->unmap, unmaplayersurfacenotify);
	LISTEN(&layer_surface->events.destroy, &l->destroy, destroylayersurfacenotify);

	l->layer_surface = layer_surface;
	l->mon = layer_surface->output->data;
	l->scene_layer = wlr_scene_layer_surface_v1_create(scene_layer, layer_surface);
	l->scene = l->scene_layer->tree;
	l->popups = surface->data = wlr_scene_tree_create(layer_surface->current.layer
			< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer);
	l->scene->node.data = l->popups->node.data = l;

	/* a layer-shell is not a Client: it closes spawn_client, otherwise the harness
	 * waits forever (see test-control.c) */
	test_layer_created(surface);

	/* The shadow of a layer surface (fuzzel, notifications, bars). It is
	 * created before the blur and lowered right away, so the blur below it —
	 * created next and lowered in turn — ends up the bottom-most node, just
	 * like a client's (see mapnotify): the blur must not sample the shadow of
	 * its own surface. shadow_layers = 0 keeps layer surfaces shadowless and
	 * ignore_list matches the layer namespace. */
	if (shadow && shadow_layers
			&& !in_shadow_ignore_list(layer_surface->namespace)) {
		l->shadow = wlr_scene_shadow_create(l->scene, 0, 0, corner_radius,
				shadow_blur_sigma, shadow_layers_color);
		wlr_scene_node_lower_to_bottom(&l->shadow->node);
	}

	if (blur && layer_surface->pending.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP) {
		l->blur = wlr_scene_blur_create(l->scene, 0, 0);
		/* Lower the blur below the layer surface */
		wlr_scene_node_lower_to_bottom(&l->blur->node);
	}

	wl_list_insert(&l->mon->layers[layer_surface->pending.layer],&l->link);
	wlr_surface_send_enter(surface, layer_surface->output);
}

void
createlocksurface(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, new_surface);
	struct wlr_session_lock_surface_v1 *lock_surface = data;
	Monitor *m = lock_surface->output->data;
	struct wlr_scene_tree *scene_tree = lock_surface->surface->data
			= wlr_scene_subsurface_tree_create(lock->scene, lock_surface->surface);
	m->lock_surface = lock_surface;

	wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
	wlr_session_lock_surface_v1_configure(lock_surface, m->m.width, m->m.height);

	LISTEN(&lock_surface->events.destroy, &m->destroy_lock_surface, destroylocksurface);
	LISTEN(&lock_surface->surface->events.commit, &m->commit_lock_surface, commitlocksurface);

	if (m == selmon)
		client_notify_enter(lock_surface->surface, wlr_seat_get_keyboard(seat));
}

void
createmon(struct wl_listener *listener, void *data)
{
	/* This event is raised by the backend when a new output (aka a display or
	 * monitor) becomes available. */
	struct wlr_output *wlr_output = data;
	const MonitorRule *r;
	size_t i;
	struct wlr_output_state state;
	Monitor *m;

	if (!wlr_output_init_render(wlr_output, alloc, drw))
		return;

	m = wlr_output->data = ecalloc(1, sizeof(*m));
	m->wlr_output = wlr_output;

	for (i = 0; i < LENGTH(m->layers); i++)
		wl_list_init(&m->layers[i]);

	wlr_output_state_init(&state);
	/* Initialize monitor state using configured rules */
	m->tagset[0] = m->tagset[1] = 1;
	for (r = monrules; r < END(monrules); r++) {
		if (!r->name || strstr(wlr_output->name, r->name)) {
			m->m.x = r->x;
			m->m.y = r->y;
			m->mfact = r->mfact;
			m->nmaster = r->nmaster;
			m->lt[0] = r->lt;
			m->lt[1] = &layouts[LENGTH(layouts) > 1 && r->lt != &layouts[1]];
			strncpy(m->ltsymbol, m->lt[m->sellt]->symbol, LENGTH(m->ltsymbol));
			wlr_output_state_set_scale(&state, r->scale);
			wlr_output_state_set_transform(&state, r->rr);
			break;
		}
	}

	m->pertag = calloc(1, sizeof(Pertag));
	m->pertag->curtag = m->pertag->prevtag = 1;

	for (i = 0; i <= TAGCOUNT; i++) {
		m->pertag->nmasters[i] = m->nmaster;
		m->pertag->mfacts[i] = m->mfact;

		m->pertag->ltidxs[i][0] = m->lt[0];
		m->pertag->ltidxs[i][1] = m->lt[1];
		m->pertag->sellts[i] = m->sellt;
	}

	/* The mode is a tuple of (width, height, refresh rate), and each
	 * monitor supports only a specific set of modes. We just pick the
	 * monitor's preferred mode; a more sophisticated compositor would let
	 * the user configure it. */
	/* Set up event listeners */
	LISTEN(&wlr_output->events.frame, &m->frame, rendermon);
	LISTEN(&wlr_output->events.destroy, &m->destroy, cleanupmon);
	LISTEN(&wlr_output->events.request_state, &m->request_state, requestmonstate);

	/* Some monitors disconnect when they are turned off and reconnect shortly
	 * after, so keep outputs that were turned off disabled. */
	if (!monoff(wlr_output)) {
		if (!(state.committed & WLR_OUTPUT_STATE_MODE))
			wlr_output_state_set_mode(&state, wlr_output_preferred_mode(wlr_output));
		wlr_output_state_set_enabled(&state, 1);
	}
	wlr_output_commit_state(wlr_output, &state);
	wlr_output_state_finish(&state);

	wl_list_insert(&mons, &m->link);
	printstatus();

	/* The xdg-protocol specifies:
	 *
	 * If the fullscreened surface is not opaque, the compositor must make
	 * sure that other screen content not part of the same surface tree (made
	 * up of subsurfaces, popups or similarly coupled surfaces) are not
	 * visible below the fullscreened surface.
	 *
	 */
	/* updatemons() will resize and set correct position */
	m->fullscreen_bg = wlr_scene_rect_create(layers[LyrFS], 0, 0, fullscreen_bg);
	wlr_scene_node_set_enabled(&m->fullscreen_bg->node, 0);

	if (blur) {
		m->blur_layer = wlr_scene_optimized_blur_create(&scene->tree, 0, 0);
		wlr_scene_node_reparent(&m->blur_layer->node, layers[LyrBlur]);
		wlr_scene_node_set_enabled(&m->blur_layer->node, 0);
	}

	/* Adds this to the output layout in the order it was configured.
	 *
	 * The output layout utility automatically adds a wl_output global to the
	 * display, which Wayland clients can see to find out information about the
	 * output (such as DPI, scale factor, manufacturer, etc).
	 */
	m->scene_output = wlr_scene_output_create(scene, wlr_output);

	if (!wlr_output->enabled) {
		updatemons(NULL, NULL);
		return;
	}
	if (m->m.x == -1 && m->m.y == -1)
		wlr_output_layout_add_auto(output_layout, wlr_output);
	else
		wlr_output_layout_add(output_layout, wlr_output, m->m.x, m->m.y);
}

void
createnotify(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client creates a new toplevel (application window). */
	struct wlr_xdg_toplevel *toplevel = data;
	Client *c = NULL;

	/* Allocate a Client for this surface */
	c = toplevel->base->data = ecalloc(1, sizeof(*c));
	c->surface.xdg = toplevel->base;
	c->rules_pending = 1;
	c->bw = borderpx;
	c->id = ++test_client_id_counter;
	wl_client_get_credentials(toplevel->base->client->client, &c->pid, NULL, NULL);
	test_client_created(c);

	LISTEN(&toplevel->base->surface->events.commit, &c->commit, commitnotify);
	LISTEN(&toplevel->base->surface->events.map, &c->map, mapnotify);
	LISTEN(&toplevel->base->surface->events.unmap, &c->unmap, unmapnotify);
	LISTEN(&toplevel->events.destroy, &c->destroy, destroynotify);
	LISTEN(&toplevel->events.request_fullscreen, &c->fullscreen, fullscreennotify);
	LISTEN(&toplevel->events.request_maximize, &c->maximize, maximizenotify);
	LISTEN(&toplevel->events.request_move, &c->move, requestmove);
	LISTEN(&toplevel->events.set_title, &c->set_title, updatetitle);
}

void
createpointer(struct wlr_pointer *pointer)
{
	struct libinput_device *device;
	if (wlr_input_device_is_libinput(&pointer->base)
			&& (device = wlr_libinput_get_device_handle(&pointer->base))) {

		if (libinput_device_config_tap_get_finger_count(device)) {
			libinput_device_config_tap_set_enabled(device, tap_to_click);
			libinput_device_config_tap_set_drag_enabled(device, tap_and_drag);
			libinput_device_config_tap_set_drag_lock_enabled(device, drag_lock);
			libinput_device_config_tap_set_button_map(device, button_map);
		}

		if (libinput_device_config_scroll_has_natural_scroll(device))
			libinput_device_config_scroll_set_natural_scroll_enabled(device, natural_scrolling);

		if (libinput_device_config_dwt_is_available(device))
			libinput_device_config_dwt_set_enabled(device, disable_while_typing);

		if (libinput_device_config_left_handed_is_available(device))
			libinput_device_config_left_handed_set(device, left_handed);

		if (libinput_device_config_middle_emulation_is_available(device))
			libinput_device_config_middle_emulation_set_enabled(device, middle_button_emulation);

		if (libinput_device_config_scroll_get_methods(device) != LIBINPUT_CONFIG_SCROLL_NO_SCROLL)
			libinput_device_config_scroll_set_method(device, scroll_method);

		if (libinput_device_config_click_get_methods(device) != LIBINPUT_CONFIG_CLICK_METHOD_NONE)
			libinput_device_config_click_set_method(device, click_method);

		if (libinput_device_config_send_events_get_modes(device))
			libinput_device_config_send_events_set_mode(device, send_events_mode);

		if (libinput_device_config_accel_is_available(device)) {
			libinput_device_config_accel_set_profile(device, accel_profile);
			libinput_device_config_accel_set_speed(device, accel_speed);
		}
	}

	wlr_cursor_attach_input_device(cursor, &pointer->base);
}

void
createpointerconstraint(struct wl_listener *listener, void *data)
{
	PointerConstraint *pointer_constraint = ecalloc(1, sizeof(*pointer_constraint));
	pointer_constraint->constraint = data;
	LISTEN(&pointer_constraint->constraint->events.destroy,
			&pointer_constraint->destroy, destroypointerconstraint);
}

void
createpopup(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client (either xdg-shell or layer-shell)
	 * creates a new popup. */
	struct wlr_xdg_popup *popup = data;
	struct PopupCommit *pc = ecalloc(1, sizeof(*pc));

	pc->base = popup->base;
	LISTEN(&popup->base->surface->events.commit, &pc->commit, commitpopup);
	LISTEN(&popup->base->events.destroy, &pc->destroy, destroypopupcommit);
}

void
cursorconstrain(struct wlr_pointer_constraint_v1 *constraint)
{
	struct wlr_pointer_constraint_v1 *old = active_constraint;
	if (old == constraint)
		return;

	/* Set first: deactivating a oneshot constraint destroys it, and
	 * destroypointerconstraint() would warp the cursor back to its hint */
	active_constraint = constraint;
	if (old)
		wlr_pointer_constraint_v1_send_deactivated(old);
	if (constraint)
		wlr_pointer_constraint_v1_send_activated(constraint);
}

void
cursorframe(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits a frame
	 * event. Frame events are sent after regular pointer events to group
	 * multiple events together. For instance, two axis events may happen at the
	 * same time, in which case a frame event won't be sent in between. */
	/* Notify the client with pointer focus of the frame event. */
	wlr_seat_pointer_notify_frame(seat);
}

void
cursorwarptohint(void)
{
	Client *c = NULL;
	double sx = active_constraint->current.cursor_hint.x;
	double sy = active_constraint->current.cursor_hint.y;

	toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
	if (c && active_constraint->current.cursor_hint.enabled) {
		wlr_cursor_warp(cursor, NULL, sx + c->geom.x + c->bw, sy + c->geom.y + c->bw);
		wlr_seat_pointer_warp(active_constraint->seat, sx, sy);
	}
}

void
destroybackend(struct wl_listener *listener, void *data)
{
	/* wlroots destroys the backend itself when the session goes away (e.g.
	 * seatd stopped at shutdown), and asserts that its listeners are gone */
	wl_list_remove(&new_output.link);
	wl_list_init(&new_output.link);
	wl_list_remove(&new_input_device.link);
	wl_list_init(&new_input_device.link);
	wl_list_remove(&backend_destroy.link);
	wl_list_init(&backend_destroy.link);
	backend = NULL;
	quit(NULL);
}

void
destroydecoration(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, destroy_decoration);
	c->decoration = NULL;

	wl_list_remove(&c->destroy_decoration.link);
	wl_list_remove(&c->set_decoration_mode.link);
}

void
destroydrag(struct wl_listener *listener, void *data)
{
	Client *c = NULL;

	/* Focus enter isn't sent during drag, so the focus didn't follow the
	 * pointer: give it now to the client the drag ended on */
	if (sloppyfocus)
		xytonode(cursor->x, cursor->y, NULL, &c, NULL, NULL, NULL);
	focusclient(c && !client_is_unmanaged(c) ? c : focustop(selmon), NULL, 1);
	motionnotify(0, NULL, 0, 0, 0, 0);
	wl_list_remove(&listener->link);
}

void
destroyidleinhibitor(struct wl_listener *listener, void *data)
{
	/* The surface is kept in the listener: wlroots >= 0.21 emits NULL as the
	 * destroy signal data. The inhibitor is still in the manager's list here,
	 * so its surface has to be excluded from the check. A client may create
	 * the inhibitor for a surface whose resource is already gone (wlroots
	 * stores NULL then), so the surface can be NULL. */
	struct IdleInhibitor *idle = wl_container_of(listener, idle, listener);
	if (idle->surface != NULL) {
		checkidleinhibitor(wlr_surface_get_root_surface(idle->surface));
	} else {
		checkidleinhibitor(NULL);
	}
	wl_list_remove(&listener->link);
	free(idle);
}

void
destroylayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, destroy);

	/* BUG REINTRODUS (test) */

	wl_list_remove(&l->link);
	wl_list_remove(&l->destroy.link);
	wl_list_remove(&l->unmap.link);
	wl_list_remove(&l->surface_commit.link);
	wlr_scene_node_destroy(&l->scene->node);
	wlr_scene_node_destroy(&l->popups->node);
	/* The wl_surface can outlive its role, e.g. with an idle inhibitor */
	l->layer_surface->surface->data = NULL;
	free(l);
}

void
destroylock(SessionLock *lock, int unlock)
{
	Monitor *m;

	wlr_seat_keyboard_notify_clear_focus(seat);
	if ((locked = !unlock))
		goto destroy;

	wlr_scene_node_set_enabled(&locked_bg->node, 0);
	/* The lock surfaces are destroyed after this: don't give them the pointer */
	wlr_scene_node_set_enabled(&lock->scene->node, 0);

	/* Give the keyboard back to a layer surface that wants it exclusively,
	 * which focusclient() then leaves it to */
	wl_list_for_each(m, &mons, link)
		arrangelayers(m);
	focusclient(focustop(selmon), NULL, 0);
	motionnotify(0, NULL, 0, 0, 0, 0);

destroy:
	wl_list_remove(&lock->new_surface.link);
	wl_list_remove(&lock->unlock.link);
	wl_list_remove(&lock->destroy.link);

	wlr_scene_node_destroy(&lock->scene->node);
	cur_lock = NULL;
	free(lock);
}

void
destroylocksurface(struct wl_listener *listener, void *data)
{
	Monitor *m = wl_container_of(listener, m, destroy_lock_surface);
	struct wlr_session_lock_surface_v1 *surface, *lock_surface = m->lock_surface;

	m->lock_surface = NULL;
	lock_surface->surface->data = NULL;
	wl_list_remove(&m->destroy_lock_surface.link);
	wl_list_remove(&m->commit_lock_surface.link);

	if (lock_surface->surface != seat->keyboard_state.focused_surface)
		return;

	if (!locked) {
		focusclient(focustop(selmon), NULL, 1);
		return;
	}

	/* The surface being destroyed is still in the list */
	if (cur_lock) {
		wl_list_for_each(surface, &cur_lock->surfaces, link) {
			if (surface != lock_surface) {
				client_notify_enter(surface->surface, wlr_seat_get_keyboard(seat));
				return;
			}
		}
	}
	wlr_seat_keyboard_clear_focus(seat);
}

void
destroynotify(struct wl_listener *listener, void *data)
{
	/* Called when the xdg_toplevel is destroyed. */
	Client *c = wl_container_of(listener, c, destroy);
	/* A pending move/resize will no longer receive applygeom() */
	test_geom_aborted(c);
	wl_list_remove(&c->destroy.link);
	wl_list_remove(&c->set_title.link);
	wl_list_remove(&c->fullscreen.link);
#ifdef XWAYLAND
	if (c->type != XDGShell) {
		wl_list_remove(&c->activate.link);
		wl_list_remove(&c->associate.link);
		wl_list_remove(&c->configure.link);
		wl_list_remove(&c->dissociate.link);
		wl_list_remove(&c->set_geometry.link);
		wl_list_remove(&c->set_hints.link);
	} else
#endif
	{
		wl_list_remove(&c->commit.link);
		wl_list_remove(&c->map.link);
		wl_list_remove(&c->unmap.link);
		wl_list_remove(&c->maximize.link);
		wl_list_remove(&c->move.link);
		if (c->decoration) {
			wl_list_remove(&c->set_decoration_mode.link);
			wl_list_remove(&c->destroy_decoration.link);
		}
	}
	free(c);
}

void
destroypointerconstraint(struct wl_listener *listener, void *data)
{
	PointerConstraint *pointer_constraint = wl_container_of(listener, pointer_constraint, destroy);

	if (active_constraint == pointer_constraint->constraint) {
		cursorwarptohint();
		active_constraint = NULL;
	}

	wl_list_remove(&pointer_constraint->destroy.link);
	free(pointer_constraint);
}

void
destroysessionlock(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, destroy);
	destroylock(lock, 0);
}

void
destroykeyboardgroup(struct wl_listener *listener, void *data)
{
	KeyboardGroup *group = wl_container_of(listener, group, destroy);
	wl_event_source_remove(group->key_repeat_source);
	wl_list_remove(&group->key.link);
	wl_list_remove(&group->modifiers.link);
	wl_list_remove(&group->destroy.link);
	wlr_keyboard_group_destroy(group->wlr_group);
	free(group);
}

Monitor *
dirtomon(enum wlr_direction dir)
{
	struct wlr_output *next;
	if (!wlr_output_layout_get(output_layout, selmon->wlr_output))
		return selmon;
	if ((next = wlr_output_layout_adjacent_output(output_layout,
			dir, selmon->wlr_output, selmon->m.x, selmon->m.y)))
		return next->data;
	if ((next = wlr_output_layout_farthest_output(output_layout,
			dir ^ (WLR_DIRECTION_LEFT | WLR_DIRECTION_RIGHT |
					WLR_DIRECTION_UP | WLR_DIRECTION_DOWN),
			selmon->wlr_output, selmon->m.x, selmon->m.y)))
		return next->data;
	return selmon;
}

void
focusclient(Client *c, LayerSurface *l, int lift)
{
	struct wlr_surface *surface, *old = seat->keyboard_state.focused_surface;
	int unused_lx, unused_ly, old_client_type;
	Client *old_c = NULL;
	LayerSurface *old_l = NULL;

	if (locked)
		return;

	/* Raise client in stacking order if requested */
	if (c && lift)
		wlr_scene_node_raise_to_top(&c->scene->node);

	if (c && client_surface(c) == old)
		return;

	old_client_type = toplevel_from_wlr_surface(old, &old_c, &old_l);

	/* Put the new client atop the focus stack and select its monitor */
	if (c && !client_is_unmanaged(c)) {
		wl_list_remove(&c->flink);
		wl_list_insert(&fstack, &c->flink);
		selmon = c->mon;
		c->isurgent = 0;

		/* Don't change border color if there is an exclusive focus or we are
		 * handling a drag operation */
		if (!(old_l && old_l->layer_surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
				&& !seat->drag)
			update_client_decorations(c);
	}

/* If an overlay is focused, don't focus or activate the client,
	 * but only update its position in fstack to render its border with focuscolor
	 * and focus it after the overlay is closed. */
	if (!l && old && (!c || client_surface(c) != old)
			&& old_client_type == LayerShell && wlr_scene_node_coords(
				&old_l->scene->node, &unused_lx, &unused_ly)
			&& old_l->layer_surface->current.layer >= ZWLR_LAYER_SHELL_V1_LAYER_TOP
			&& old_l->layer_surface->current.keyboard_interactive == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)
		return;

	if (focused_client && focused_client != c && !(c && client_is_unmanaged(c))) {
		struct wlr_surface *s = client_surface(focused_client);
		if (c)
			update_client_decorations(focused_client);
		if (s && s->mapped)
			client_activate_surface(s, 0);
		focused_client = NULL;
	}
	printstatus();

	if (!c && !l) {
		/* With no client, all we have left is to clear focus */
		input_method_relay_set_focus(input_method_relay, NULL);
		wlr_seat_keyboard_notify_clear_focus(seat);
		return;
	}

	surface = c ? client_surface(c) : l->layer_surface->surface;
	input_method_relay_set_focus(input_method_relay, surface);
	client_notify_enter(surface, wlr_seat_get_keyboard(seat));

	if (l)
		return;

	client_activate_surface(surface, 1);
	motionnotify(0, NULL, 0, 0, 0, 0);

	if (!client_is_unmanaged(c))
		focused_client = c;
}

void
focusmon(const Arg *arg)
{
	int i = 0, nmons = wl_list_length(&mons);
	if (!selmon)
		return;
	if (nmons) {
		do /* don't switch to disabled mons */
			selmon = dirtomon(arg->i);
		while (!selmon->wlr_output->enabled && i++ < nmons);
	}
	focusclient(focustop(selmon), NULL, 1);
}

void
focusstack(const Arg *arg)
{
	/* Focus the next or previous client (in tiling order) on selmon */
	Client *c, *sel = focustop(selmon);
	if (!sel || (sel->isfullscreen && !client_has_children(sel)))
		return;
	if (arg->i > 0) {
		wl_list_for_each(c, &sel->link, link) {
			if (&c->link == &clients)
				continue; /* wrap past the sentinel node */
			if (VISIBLEON(c, selmon))
				break; /* found it */
		}
	} else {
		wl_list_for_each_reverse(c, &sel->link, link) {
			if (&c->link == &clients)
				continue; /* wrap past the sentinel node */
			if (VISIBLEON(c, selmon))
				break; /* found it */
		}
	}
	/* If only one client is visible on selmon, then c == sel */
	focusclient(c, NULL, 1);
}

/* We probably should change the name of this: it sounds like it
 * will focus the topmost client of this mon, when actually will
 * only return that client */
Client *
focustop(Monitor *m)
{
	Client *c, *fs = NULL;

	wl_list_for_each(c, &fstack, flink) {
		if (VISIBLEON(c, m) && c->isfullscreen) {
			fs = c;
			break;
		}
	}

	/* A fullscreen client's children are shown above it */
	wl_list_for_each(c, &fstack, flink)
		if (VISIBLEON(c, m) && (!fs || c == fs || client_get_parent(c) == fs))
			return c;
	return NULL;
}

void
forgetoffmons(void)
{
	/* Forget the outputs that were unplugged while off, or they would stay
	 * off when plugged in again */
	char **name, **kept = offmons.data;
	Monitor *m;

	wl_array_for_each(name, &offmons) {
		wl_list_for_each(m, &mons, link)
			if (!strcmp(*name, m->wlr_output->name))
				break;
		if (&m->link != &mons)
			*kept++ = *name;
		else
			free(*name);
	}
	offmons.size = (char *)kept - (char *)offmons.data;
}

void
fullscreennotify(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, fullscreen);
	setfullscreen(c, client_wants_fullscreen(c));
}

void
gpureset(struct wl_listener *listener, void *data)
{
	struct wlr_renderer *old_drw = drw;
	struct wlr_allocator *old_alloc = alloc;
	struct Monitor *m;
	if (!(drw = wlr_renderer_autocreate(backend)))
		die("couldn't recreate renderer");

	if (!(alloc = wlr_allocator_autocreate(backend, drw)))
		die("couldn't recreate allocator");

	wl_list_remove(&gpu_reset.link);
	wl_signal_add(&drw->events.lost, &gpu_reset);

	wlr_compositor_set_renderer(compositor, drw);

	wl_list_for_each(m, &mons, link) {
		wlr_output_init_render(m->wlr_output, alloc, drw);
	}

	wlr_allocator_destroy(old_alloc);
	wlr_renderer_destroy(old_drw);
}

void
handlesig(int signo)
{
	if (signo == SIGCHLD)
		while (waitpid(-1, NULL, WNOHANG) > 0);
	else if (signo == SIGINT || signo == SIGTERM)
		quit(NULL);
}

void
incnmaster(const Arg *arg)
{
	if (!arg || !selmon)
		return;
	selmon->nmaster = selmon->pertag->nmasters[selmon->pertag->curtag] = MAX(selmon->nmaster + arg->i, 0);
	arrange(selmon);
}

void
inputdevice(struct wl_listener *listener, void *data)
{
	/* This event is raised by the backend when a new input device becomes
	 * available. */
	struct wlr_input_device *device = data;
	uint32_t caps;

	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		createkeyboard(wlr_keyboard_from_input_device(device));
		break;
	case WLR_INPUT_DEVICE_POINTER:
		createpointer(wlr_pointer_from_input_device(device));
		break;
	default:
		/* TODO handle other input device types */
		break;
	}

	/* We need to let the wlr_seat know what our capabilities are, which is
	 * communiciated to the client. In dwl we always have a cursor, even if
	 * there are no pointer devices, so we always include that capability. */
	/* TODO do we actually require a cursor? */
	caps = WL_SEAT_CAPABILITY_POINTER;
	if (!wl_list_empty(&kb_group->wlr_group->devices))
		caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	wlr_seat_set_capabilities(seat, caps);
}

const Key *
keybinding(uint32_t mods, xkb_keysym_t sym)
{
	/*
	 * Here we handle compositor keybindings. This is when the compositor is
	 * processing keys, rather than passing them on to the client for its own
	 * processing.
	 */
	const Key *k;
	for (k = keys; k < END(keys); k++) {
		if (CLEANMASK(mods) == CLEANMASK(k->mod) && sym == k->keysym && k->func)
			return k;
	}
	return NULL;
}

void
keypress(struct wl_listener *listener, void *data)
{
	/* This event is raised when a key is pressed or released. */
	KeyboardGroup *group = wl_container_of(listener, group, key);
	struct wlr_keyboard_key_event *event = data;

	/* Translate libinput keycode -> xkbcommon */
	uint32_t keycode = event->keycode + 8;
	struct wlr_keyboard *kb = &group->wlr_group->keyboard;
	xkb_layout_index_t layout = xkb_state_key_get_layout(kb->xkb_state, keycode);
	int handled = 0;

	// Get the keysyms for level 0 (normal) and level 1 (shifted)
	// Only one keysym for each level:
	// multiple keysyms per keycode don't really exist in the real world
	for (int i = 0; i < 2; i++)
		group->keysyms[i] = keymap_get_one_sym_by_level(kb->keymap, keycode, layout, i);
	group->mods = wlr_keyboard_get_modifiers(&group->wlr_group->keyboard);

	wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

	/* On _press_ if there is no active screen locker,
	 * attempt to process a compositor keybinding. */
	if (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		for (int i = 0; i < 2; i++) {
			const Key *key = keybinding(group->mods, group->keysyms[i]);
			if (key) {
				if (event->keycode < LENGTH(consumed))
					consumed[event->keycode] = 1;
				key->func(&key->arg);
				handled = 1;
				break;
			}
		}
	}

	if (handled && group->wlr_group->keyboard.repeat_info.delay > 0)
		wl_event_source_timer_update(group->key_repeat_source,
				group->wlr_group->keyboard.repeat_info.delay);
	else
		wl_event_source_timer_update(group->key_repeat_source, 0);

	if (handled)
		return;

	if (event->keycode < LENGTH(consumed) && consumed[event->keycode]) {
		if (event->state == WL_KEYBOARD_KEY_STATE_RELEASED)
			consumed[event->keycode] = 0;
		return; /* Don't pass to the client the release event of a handled key-press */
	}

	if (input_method_keyboard_grab_forward_key(group, event))
		return;
	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	/* Pass unhandled keycodes along to the client. */
	wlr_seat_keyboard_notify_key(seat, event->time_msec,
			event->keycode, event->state);
}

void
keypressmod(struct wl_listener *listener, void *data)
{
	/* This event is raised when a modifier key, such as shift or alt, is
	 * pressed. We simply communicate this to the client. */
	KeyboardGroup *group = wl_container_of(listener, group, modifiers);

	if (input_method_keyboard_grab_forward_modifiers(group))
		return;

	wlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);
	/* Send modifiers to the client. */
	wlr_seat_keyboard_notify_modifiers(seat,
			&group->wlr_group->keyboard.modifiers);
}

int
keyrepeat(void *data)
{
	KeyboardGroup *group = data;
	/* a vt switch takes the keyboard mid-press and the release never arrives */
	if (locked || group->wlr_group->keyboard.repeat_info.rate <= 0
			|| (session && !session->active))
		return 0;

	wl_event_source_timer_update(group->key_repeat_source,
			1000 / group->wlr_group->keyboard.repeat_info.rate);

	for (int i = 0; i < 2; i++) {
		const Key *key = keybinding(group->mods, group->keysyms[i]);
		if (key) {
			key->func(&key->arg);
			break;
		}
	}

	return 0;
}

void
killclient(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		client_send_close(sel);
}

void
locksession(struct wl_listener *listener, void *data)
{
	struct wlr_session_lock_v1 *session_lock = data;
	SessionLock *lock;
	wlr_scene_node_set_enabled(&locked_bg->node, 1);
	if (cur_lock) {
		wlr_session_lock_v1_destroy(session_lock);
		return;
	}
	lock = session_lock->data = ecalloc(1, sizeof(*lock));
	/* The keyboard grab of a popup or of a drag would keep the focus from
	 * changing, and focusclient() leaves it to a layer surface that has it
	 * exclusively */
	wlr_seat_keyboard_end_grab(seat);
	focusclient(NULL, NULL, 0);
	input_method_relay_set_focus(input_method_relay, NULL);
	wlr_seat_keyboard_notify_clear_focus(seat);

	lock->scene = wlr_scene_tree_create(layers[LyrBlock]);
	cur_lock = lock->lock = session_lock;
	locked = 1;

	/* Cancel any interactive move/resize and take the pointer focus away
	 * from the clients below the lock screen */
	cursor_mode = CurNormal;
	grabc = NULL;
	motionnotify(0, NULL, 0, 0, 0, 0);

	LISTEN(&session_lock->events.new_surface, &lock->new_surface, createlocksurface);
	LISTEN(&session_lock->events.destroy, &lock->destroy, destroysessionlock);
	LISTEN(&session_lock->events.unlock, &lock->unlock, unlocksession);

	wlr_session_lock_v1_send_locked(session_lock);
}

void
mapnotify(struct wl_listener *listener, void *data)
{
	/* Called when the surface is mapped, or ready to display on-screen. */
	Client *p = NULL;
	Client *w, *c = wl_container_of(listener, c, map);
	Monitor *m;
	int cascades;
	Client *cc;

	struct wlr_ext_foreign_toplevel_handle_v1_state foreign_toplevel_state = {
		.app_id = client_get_appid(c),
		.title = client_get_title(c),
	};

	/* Create scene tree for this client: for a managed one the tree is the
	 * client's decoration, which creates the border, the shadow and the blur
	 * nodes under it and the four plain borders above it; the surface goes
	 * between them (see wlr_scene_decoration_content()). An unmanaged client
	 * (X11 override-redirect) has no decoration at all. */
	struct wlr_scene_tree *content = NULL;
	if (client_is_unmanaged(c)) {
		c->scene = wlr_scene_tree_create(layers[LyrTile]);
		content = c->scene;
	} else {
		c->decor = wlr_scene_decoration_create(layers[LyrTile]);
		c->scene = wlr_scene_decoration_tree(c->decor);
		content = wlr_scene_decoration_content(c->decor);
	}
	client_surface(c)->data = c->scene;
	/* Enabled later by a call to arrange() */
	wlr_scene_node_set_enabled(&c->scene->node, client_is_unmanaged(c));
	c->scene_surface = c->type == XDGShell
			? wlr_scene_xdg_surface_create(content, c->surface.xdg)
			: wlr_scene_subsurface_tree_create(content, client_surface(c));
	c->scene->node.data = c->scene_surface->node.data = c;

	client_get_geometry(c, &c->geom);

	/* Effects that apply to both XDG and Xwayland clients. Set here (and not in
	 * the client constructors) so a new client type cannot miss them */
	c->opacity = opacity;
	c->corner_radius = corner_radius;

	/* Handle unmanaged clients first so we can return prior create borders */
	if (client_is_unmanaged(c)) {
		/* Unmanaged clients always are floating */
		wlr_scene_node_reparent(&c->scene->node, layers[LyrUnmanaged]);
		wlr_scene_node_set_position(&c->scene->node, c->geom.x, c->geom.y);
		if (client_wants_focus(c))
			focusclient(c, NULL, 1);
		goto unset_fullscreen;
	}

	/* Where the borders come from: the decoration draws them (see
	 * wlr_scene_decoration_create()). What is left here is the bookkeeping the
	 * frame stats want, which used to be "the node was not created". */
	if (corner_radius <= 0 && c->mon != NULL) {
		struct wlr_frame_stats *stats = wlr_output_frame_stats(c->mon->wlr_output);
		if (stats != NULL) {
			stats->corner_no_round++;
		}
	}
	if (!shadow && c->mon != NULL) {
		struct wlr_frame_stats *stats = wlr_output_frame_stats(c->mon->wlr_output);
		if (stats != NULL) {
			stats->shadow_no_node++;
		}
	}

	/* Initialize client geometry with room for border */
	c->geom.width += 2 * c->bw;
	c->geom.height += 2 * c->bw;
	if (client_is_x11(c)) {
		int x = c->geom.x - (int)c->bw, y = c->geom.y - (int)c->bw;
		c->geom.x = c->geom.x < sgeom.x ? x : MAX(x, sgeom.x);
		c->geom.y = c->geom.y < sgeom.y ? y : MAX(y, sgeom.y);
		/* X11 clients set the fullscreen state before mapping, with no request */
		c->isfullscreen = client_wants_fullscreen(c);
	}

	/* Insert this client into client lists. */
	if (clients.prev)
		/* tile at the bottom */
		wl_list_insert(clients.prev, &c->link);
	else
		wl_list_insert(&clients, &c->link);
	wl_list_insert(&fstack, &c->flink);

	c->foreign_toplevel_handle = wlr_ext_foreign_toplevel_handle_v1_create(
			foreign_toplevel_list, &foreign_toplevel_state);
	c->foreign_toplevel_handle->data = c;
	c->image_capture_scene = wlr_scene_create();
	c->image_capture_scene->restack_xwayland_surfaces = 0;
	c->image_capture_tree = c->type == XDGShell
			? wlr_scene_xdg_surface_create(&c->image_capture_scene->tree, c->surface.xdg)
			: wlr_scene_subsurface_tree_create(&c->image_capture_scene->tree, client_surface(c));


	/* Set initial monitor, tags, floating status, and focus:
	 * we always consider floating, clients that have parent and thus
	 * we set the same tags and monitor as its parent.
	 * If there is no parent, apply rules */
	if ((p = client_get_parent(c))) {
		c->isfloating = 1;
		/* An unmanaged parent has no monitor */
		setmon(c, p->mon ? p->mon : selmon, p->tags);
	} else {
		applyrules(c);
	}

	/* Never cascade a window that is or is about to become fullscreen.
	 * Firefox maps the window used for a fullscreen video (and kiosk mode) as
	 * a *new* toplevel that requests fullscreen in its initial commit:
	 * setfullscreen() has already set c->isfullscreen by then and returned
	 * early on the unmapped surface, so the box the client will fill is only
	 * known later. Capping and offsetting it here would leave a "fullscreen"
	 * window at maxfloat size, shifted by the cascade; mpv does not map a new
	 * toplevel, which is why it was unaffected. client_wants_fullscreen()
	 * covers the requests that have not reached setfullscreen() yet, i.e. the
	 * client wants fullscreen but c->isfullscreen is still unset. */
	if (!c->isfullscreen && !client_wants_fullscreen(c)) {
		/* Floating windows: cap the size at maxfloat of the workarea (a
			* workspace-sized float looks tiled, hiding the next window underneath),
			* never enlarging windows the client requested smaller. Center the
			* window on its monitor instead of trusting a geometry (such as x=0,y=0)
			* that can land almost entirely outside the workarea of a secondary
			* monitor, leaving a 1px sliver. Each new float is offset floatstep px
			* down-right from the center for each float already open on the monitor,
			* so stacked windows stay visible. resize() -> applybounds() still
			* enforces the client's min/max size hints, so the cap can't produce
			* tiny windows. X11 clients request their own position, so leave those
			* alone. */
#ifdef XWAYLAND
		if (c->isfloating && !client_is_x11(c) && c->mon) {
#else
		if (c->isfloating && c->mon) {
#endif
			c->geom.width = MIN(c->geom.width, (int)(c->mon->w.width * maxfloat));
			c->geom.height = MIN(c->geom.height, (int)(c->mon->w.height * maxfloat));
			cascades = 0;
			wl_list_for_each(cc, &clients, link)
				if (cc != c && cc->isfloating && cc->mon == c->mon)
					cascades++;
			/* Keep the cascade inside the workarea */
			cascades = MIN(cascades, MAX(0, c->mon->w.width - c->geom.width) / floatstep);
			cascades = MIN(cascades, MAX(0, c->mon->w.height - c->geom.height) / floatstep);
			c->geom.x = c->mon->w.x + (c->mon->w.width - c->geom.width) / 2 + cascades * floatstep;
			c->geom.y = c->mon->w.y + (c->mon->w.height - c->geom.height) / 2 + cascades * floatstep;
			resize(c, c->geom, 0);
		}
	}
	printstatus();

	update_client_decorations(c);

	/* The window arrives with its decoration, so the fade covers both */
	open_animation_start(c);

unset_fullscreen:
	m = c->mon ? c->mon : xytomon(c->geom.x, c->geom.y);
	wl_list_for_each(w, &clients, link) {
		if (w != c && w != p && w->isfullscreen && m == w->mon && (w->tags & c->tags)) {
			setfullscreen(w, 0);
			/* setmon() focused w because focustop() prefers fullscreen clients */
			focusclient(focustop(selmon), NULL, 1);
		}
	}
}

void
maximizenotify(struct wl_listener *listener, void *data)
{
	/* This event is raised when a client would like to maximize itself,
	 * typically because the user clicked on the maximize button on
	 * client-side decorations. dwl doesn't support maximization, but
	 * to conform to xdg-shell protocol we still must send a configure.
	 * Since xdg-shell protocol v5 we should ignore request of unsupported
	 * capabilities, just schedule a empty configure when the client uses <5
	 * protocol version
	 * wlr_xdg_surface_schedule_configure() is used to send an empty reply. */
	Client *c = wl_container_of(listener, c, maximize);
	if (c->surface.xdg->initialized
			&& wl_resource_get_version(c->surface.xdg->toplevel->resource)
					< XDG_TOPLEVEL_WM_CAPABILITIES_SINCE_VERSION)
		wlr_xdg_surface_schedule_configure(c->surface.xdg);
}

void
monocle(Monitor *m)
{
	Client *c;
	int n = 0;

	wl_list_for_each(c, &clients, link) {
		if (!VISIBLEON(c, m) || c->isfloating || c->isfullscreen)
			continue;
		resize(c, m->w, 0);
		n++;
	}
	if (n)
		snprintf(m->ltsymbol, LENGTH(m->ltsymbol), "[%d]", n);
	if ((c = focustop(m)))
		wlr_scene_node_raise_to_top(&c->scene->node);
}

void
motionabsolute(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits an _absolute_
	 * motion event, from 0..1 on each axis. This happens, for example, when
	 * wlroots is running under a Wayland window rather than KMS+DRM, and you
	 * move the mouse over the window. You could enter the window from any edge,
	 * so we have to warp the mouse there. Also, some hardware emits these events. */
	struct wlr_pointer_motion_absolute_event *event = data;
	double lx, ly, dx, dy;

	if (!event->time_msec) /* this is 0 with virtual pointers */
		wlr_cursor_warp_absolute(cursor, &event->pointer->base, event->x, event->y);

	wlr_cursor_absolute_to_layout_coords(cursor, &event->pointer->base, event->x, event->y, &lx, &ly);
	dx = lx - cursor->x;
	dy = ly - cursor->y;
	motionnotify(event->time_msec, &event->pointer->base, dx, dy, dx, dy);
}

char **
monoff(struct wlr_output *wlr_output)
{
	char **name;
	wl_array_for_each(name, &offmons) {
		if (!strcmp(*name, wlr_output->name))
			return name;
	}
	return NULL;
}

void
motionnotify(uint32_t time, struct wlr_input_device *device, double dx, double dy,
		double dx_unaccel, double dy_unaccel)
{
	int nx, ny;
	double sx = 0, sy = 0, sx_confined, sy_confined;
	Client *c = NULL, *w = NULL;
	LayerSurface *l = NULL, *focusedl = NULL;
	struct wlr_surface *surface = NULL;

	/* time is 0 in internal calls meant to restore pointer focus. */
	if (time) {
		wlr_relative_pointer_manager_v1_send_relative_motion(
				relative_pointer_mgr, seat, (uint64_t)time * 1000,
				dx, dy, dx_unaccel, dy_unaccel);

		/* Only the constraint of the surface with the pointer is active */
		cursorconstrain(wlr_pointer_constraints_v1_constraint_for_surface(
				pointer_constraints, seat->pointer_state.focused_surface, seat));

		if (active_constraint && cursor_mode != CurResize && cursor_mode != CurMove) {
			toplevel_from_wlr_surface(active_constraint->surface, &c, NULL);
			if (c && active_constraint->surface == seat->pointer_state.focused_surface) {
				sx = cursor->x - c->geom.x - c->bw;
				sy = cursor->y - c->geom.y - c->bw;
				if (wlr_region_confine(&active_constraint->region, sx, sy,
						sx + dx, sy + dy, &sx_confined, &sy_confined)) {
					dx = sx_confined - sx;
					dy = sy_confined - sy;
				}

				if (active_constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED)
					return;
			}
		}

		wlr_cursor_move(cursor, device, dx, dy);
		wlr_idle_notifier_v1_notify_activity(idle_notifier, seat);

		/* Update selmon (even while dragging a window) */
		if (sloppyfocus)
			selmon = xytomon(cursor->x, cursor->y);
	}

	/* Update drag icon's position */
	wlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x), (int)round(cursor->y));

	/* If we are currently grabbing the mouse, handle and return */
	if (cursor_mode == CurMove) {
		if (!selmon)
			return;
		/* Move the grabbed client to the new position. */
		nx = (int)round(cursor->x) - grabcx;
		ny = (int)round(cursor->y) - grabcy;
		if (abs(selmon->w.x - nx) < (int)snap)
			nx = selmon->w.x;
		else if (abs((selmon->w.x + selmon->w.width) - (nx + grabc->geom.width)) < (int)snap)
			nx = selmon->w.x + selmon->w.width - grabc->geom.width;
		if (abs(selmon->w.y - ny) < (int)snap)
			ny = selmon->w.y;
		else if (abs((selmon->w.y + selmon->w.height) - (ny + grabc->geom.height)) < (int)snap)
			ny = selmon->w.y + selmon->w.height - grabc->geom.height;
		resize(grabc, (struct wlr_box){.x = nx, .y = ny,
			.width = grabc->geom.width, .height = grabc->geom.height}, 1);
		return;
	} else if (cursor_mode == CurResize) {
		/* Resize by moving only the grabbed edges; the opposite
		 * edges (and their coordinates) stay fixed. */
		struct wlr_box g = grab_geom;
		int mx = (int)round(cursor->x) - grab_x0;
		int my = (int)round(cursor->y) - grab_y0;
		if (grab_left) {
			g.x += mx;
			g.width -= mx;
		} else {
			g.width += mx;
		}
		if (grab_top) {
			g.y += my;
			g.height -= my;
		} else {
			g.height += my;
		}
		resize(grabc, g, 1);
		return;
	}

	/* Find the client under the pointer and send the event along. */
	xytonode(cursor->x, cursor->y, &surface, &c, &l, &sx, &sy);

	if (cursor_mode == CurPressed && !seat->drag
			&& surface != seat->pointer_state.focused_surface
			&& toplevel_from_wlr_surface(seat->pointer_state.focused_surface, &w, &focusedl) >= 0) {
		c = w;
		surface = seat->pointer_state.focused_surface;
		sx = cursor->x - (focusedl ? focusedl->scene->node.x : w->geom.x);
		sy = cursor->y - (focusedl ? focusedl->scene->node.y : w->geom.y);
	}

	/* If there's no client surface under the cursor, set the cursor image to a
	 * default. This is what makes the cursor image appear when you move it
	 * off of a client or over its border. */
	if (!surface && !seat->drag)
		wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

	pointerfocus(c, l, surface, sx, sy, time);

	/* The pointer may be on another surface now (moved or warped there) */
	cursorconstrain(wlr_pointer_constraints_v1_constraint_for_surface(
			pointer_constraints, seat->pointer_state.focused_surface, seat));
}

void
motionrelative(struct wl_listener *listener, void *data)
{
	/* This event is forwarded by the cursor when a pointer emits a _relative_
	 * pointer motion event (i.e. a delta) */
	struct wlr_pointer_motion_event *event = data;
	/* The cursor doesn't move unless we tell it to. The cursor automatically
	 * handles constraining the motion to the output layout, as well as any
	 * special configuration applied for the specific input device which
	 * generated the event. You can pass NULL for the device if you want to move
	 * the cursor around without any input. */
	motionnotify(event->time_msec, &event->pointer->base, event->delta_x, event->delta_y,
			event->unaccel_dx, event->unaccel_dy);
}

void
moveresize(const Arg *arg)
{
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	xytonode(cursor->x, cursor->y, NULL, &grabc, NULL, NULL, NULL);
	if (!grabc || client_is_unmanaged(grabc) || grabc->isfullscreen || !grabc->mon)
		return;

	/* Float the window and tell motionnotify to grab it */
	if (grabc->mon->lt[grabc->mon->sellt]->arrange)
		setfloating(grabc, 1);
	switch (arg->ui) {
	case CurMove:
		beginmove(grabc);
		break;
	case CurResize:
		cursor_mode = CurResize;
		/* Remember the grab point and initial geometry; the window
		 * only changes size by the amount the cursor has *moved*
		 * since the grab, so pressing doesn't shrink it to the cursor.
		 * The grabbed edges move, the opposite edges stay put
		 * (dragging the left edge left grows the window leftwards,
		 * dragging the right edge left shrinks it). */
		grab_x0 = (int)round(cursor->x);
		grab_y0 = (int)round(cursor->y);
		grab_geom = grabc->geom;
		grab_left = grab_x0 < grab_geom.x + grab_geom.width / 2;
		grab_top = grab_y0 < grab_geom.y + grab_geom.height / 2;
		wlr_cursor_set_xcursor(cursor, cursor_mgr,
			grab_left ? (grab_top ? "nw-resize" : "sw-resize")
				  : (grab_top ? "ne-resize" : "se-resize"));
		break;
	}
}

void
outputmgrapply(struct wl_listener *listener, void *data)
{
	struct wlr_output_configuration_v1 *config = data;
	outputmgrapplyortest(config, 0);
}

void
outputmgrapplyortest(struct wlr_output_configuration_v1 *config, int test)
{
	/*
	 * Called when a client such as wlr-randr requests a change in output
	 * configuration. This is only one way that the layout can be changed,
	 * so any Monitor information should be updated by updatemons() after an
	 * output_layout.change event, not here.
	 */
	struct wlr_output_configuration_head_v1 *config_head;
	size_t states_len, i;
	struct wlr_output_swapchain_manager swapchain_manager;
	struct wlr_backend_output_state *states =
		wlr_output_configuration_v1_build_state(config, &states_len);
	int ok = 0;

	if (!states) {
		wlr_output_configuration_v1_send_failed(config);
		return;
	}

	/* Outputs that reconnected while off were never modeset, so clients
	 * enabling them without choosing a mode request a 0x0 custom mode */
	for (i = 0; i < states_len; i++) {
		struct wlr_output_state *state = &states[i].base;
		if (state->enabled && state->mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM
				&& !state->custom_mode.width && !state->custom_mode.height)
			wlr_output_state_set_mode(state, wlr_output_preferred_mode(states[i].output));
	}

	wlr_output_swapchain_manager_init(&swapchain_manager, backend);

	ok = wlr_output_swapchain_manager_prepare(&swapchain_manager, states, states_len);
	if (!ok || test)
		goto out;

	for (i = 0; i < states_len; i++) {
		Monitor *m = states[i].output->data;
		struct wlr_scene_output_state_options opts = {
			.swapchain = wlr_output_swapchain_manager_get_swapchain(
					&swapchain_manager, states[i].output),
		};
		if (!(ok = wlr_scene_output_build_state(m->scene_output, &states[i].base, &opts)))
			goto out;
	}

	if (!(ok = wlr_backend_commit(backend, states, states_len)))
		goto out;

	wlr_output_swapchain_manager_apply(&swapchain_manager);

	wl_list_for_each(config_head, &config->heads, link) {
		struct wlr_output *wlr_output = config_head->state.output;
		Monitor *m = wlr_output->data;

		/* Ensure displays previously disabled by wlr-output-power-management-v1
		 * are properly handled*/
		m->asleep = 0;
		setmonoff(wlr_output, !config_head->state.enabled);

		/* Don't move monitors if position wouldn't change. This avoids
		 * wlroots marking the output as manually configured.
		 * wlr_output_layout_add does not like disabled outputs */
		if (config_head->state.enabled
				&& (m->m.x != config_head->state.x || m->m.y != config_head->state.y
					|| !wlr_output_layout_get(output_layout, wlr_output))) {
			wlr_output_layout_add(output_layout, wlr_output,
					config_head->state.x, config_head->state.y);
		}
	}

out:
	wlr_output_swapchain_manager_finish(&swapchain_manager);
	for (i = 0; i < states_len; i++)
		wlr_output_state_finish(&states[i].base);

	free(states);

	if (ok)
		wlr_output_configuration_v1_send_succeeded(config);
	else
		wlr_output_configuration_v1_send_failed(config);
	wlr_output_configuration_v1_destroy(config);

	/* https://codeberg.org/dwl/dwl/issues/577 */
	updatemons(NULL, NULL);
}

void
outputmgrtest(struct wl_listener *listener, void *data)
{
	struct wlr_output_configuration_v1 *config = data;
	outputmgrapplyortest(config, 1);
}

void
pointerfocus(Client *c, LayerSurface *l, struct wlr_surface *surface, double sx, double sy,
		uint32_t time)
{
	struct timespec now;

	/* The keyboard focus can't change during a drag, see destroydrag() */
	if (surface != seat->pointer_state.focused_surface && sloppyfocus && time
			&& !seat->drag) {
		if (c && (!client_is_unmanaged(c) || client_wants_focus(c))) {
			focusclient(c, NULL, 0);
		} else if (l && l->layer_surface->current.keyboard_interactive) {
			focusclient(NULL, l, 0);
		}
	}

	/* If surface is NULL, clear pointer focus */
	if (!surface) {
		wlr_seat_pointer_notify_clear_focus(seat);
		return;
	}

	if (!time) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		time = now.tv_sec * 1000 + now.tv_nsec / 1000000;
	}

	/* Let the client know that the mouse cursor has entered one
	 * of its surfaces, and make keyboard focus follow if desired.
	 * wlroots makes this a no-op if surface is already focused */
	wlr_seat_pointer_notify_enter(seat, surface, sx, sy);
	wlr_seat_pointer_notify_motion(seat, time, sx, sy);
}

void
printstatus(void)
{
	Monitor *m = NULL;
	Client *c;
	uint32_t occ, urg, sel;

	wl_list_for_each(m, &mons, link) {
		occ = urg = 0;
		wl_list_for_each(c, &clients, link) {
			if (c->mon != m)
				continue;
			occ |= c->tags;
			if (c->isurgent)
				urg |= c->tags;
		}
		if ((c = focustop(m))) {
			printf("%s title %s\n", m->wlr_output->name, client_get_title(c));
			printf("%s appid %s\n", m->wlr_output->name, client_get_appid(c));
			printf("%s fullscreen %d\n", m->wlr_output->name, c->isfullscreen);
			printf("%s floating %d\n", m->wlr_output->name, c->isfloating);
			sel = c->tags;
		} else {
			printf("%s title \n", m->wlr_output->name);
			printf("%s appid \n", m->wlr_output->name);
			printf("%s fullscreen \n", m->wlr_output->name);
			printf("%s floating \n", m->wlr_output->name);
			sel = 0;
		}

		printf("%s selmon %u\n", m->wlr_output->name, m == selmon);
		printf("%s tags %"PRIu32" %"PRIu32" %"PRIu32" %"PRIu32"\n",
			m->wlr_output->name, occ, m->tagset[m->seltags], sel, urg);
		printf("%s layout %s\n", m->wlr_output->name, m->ltsymbol);
	}
	fflush(stdout);
}

void
powermgrsetmode(struct wl_listener *listener, void *data)
{
	struct wlr_output_power_v1_set_mode_event *event = data;
	struct wlr_output_state state = {0};
	Monitor *m = event->output->data;

	if (!m)
		return;

	if (event->mode)
		forgetoffmons();
	m->gamma_lut_changed = 1; /* Reapply gamma LUT when re-enabling the output */
	wlr_output_state_set_enabled(&state, event->mode);
	/* The output was reconnected while off and was never modeset */
	if (event->mode && !m->wlr_output->current_mode)
		wlr_output_state_set_mode(&state, wlr_output_preferred_mode(m->wlr_output));
	setmonoff(m->wlr_output, !event->mode);
	wlr_output_commit_state(m->wlr_output, &state);

	m->asleep = !event->mode;
	updatemons(NULL, NULL);
}

void
quit(const Arg *arg)
{
	wl_display_terminate(dpy);
}

/* Frame time sampling for the test-harness: the samples and the command that
 * starts/stops it live in test-control.c (included at the end of this file).
 * Sampling is off unless a perf workload runs, so the GL timer query costs
 * nothing in normal use. */
static bool test_perf_sampling;
static struct wlr_scene_timer *test_perf_timer_next(Monitor *m);

static int64_t
animation_now(void)
{
	struct timespec now;

	if (animation_clock_pinned)
		return animation_clock_ms;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

void
open_animation_start(Client *c)
{
	if (open_animation_ms <= 0 || c->scene == NULL || c->animation_ms > 0)
		return;

	c->animation_ms = open_animation_ms;
	c->animation_start = animation_now();
	/* The fade is wlroots': the window says where it is in it, nothing here
	 * knows what a shader is. Set at progress 0 now, so the first frame after
	 * this is the start of the animation and not the window it will become. */
	wlr_scene_node_set_animation_fade(&c->scene->node,
		WLR_SCENE_ANIMATION_FADE_IN, 0.0f);
}

void
open_animation_stop(Client *c)
{
	if (c->animation_ms <= 0)
		return;
	c->animation_ms = 0;
	/* Progress 1 takes the slot off: the window is drawn as it is */
	wlr_scene_node_set_animation_fade(&c->scene->node,
		WLR_SCENE_ANIMATION_FADE_IN, 1.0f);
}

/* Moves every running animation to the current clock and returns how many are
 * still running. The slot is the whole state: the scene draws it, and this is
 * the only place that knows how far along the animation is. */
int
animation_update(void)
{
	const int64_t now = animation_now();
	Client *c;
	int running = 0;

	/* Nothing can be animating and nothing can start: the frame costs one
	 * comparison, which is what "the effects are off" has to mean here */
	if (open_animation_ms <= 0 && animations_running <= 0)
		return 0;

	wl_list_for_each(c, &clients, link) {
		float progress;

		if (c->animation_ms <= 0)
			continue;

		progress = (float)(now - c->animation_start) / (float)c->animation_ms;
		if (progress >= 1.0f) {
			open_animation_stop(c);
			continue;
		}

		wlr_scene_node_set_animation_fade(&c->scene->node,
			WLR_SCENE_ANIMATION_FADE_IN, progress);
		running++;
	}

	animations_running = running;
	return running;
}

void
refocuspointer(void *data)
{
	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
rendermon(struct wl_listener *listener, void *data)
{
	/* This function is called every time an output is ready to display a frame,
	 * generally at the output's refresh rate (e.g. 60Hz). */
	Monitor *m = wl_container_of(listener, m, frame);
	Monitor *m2;
	struct wlr_scene_output_state_options options = {0};
	struct timespec now;

	/* Before the frame is decided on, not after: moving an animation damages
	 * the window, and that damage is what makes this frame worth rendering. */
	animation_update();

	if (!wlr_scene_output_needs_frame(m->scene_output)) {
		return;
	}

	output_configure_scene(&m->scene_output->scene->tree.node, m->wlr_output->scale);

	if (test_perf_sampling) {
		/* A timer of its own, not the same one every frame: the reading of a
		 * frame is only there once the GPU has finished that frame, and on a
		 * slow GPU that is more than one frame later. Taking the next slot
		 * reads the frame that used it and waits for it if it is still
		 * running, so no sample is lost and the queue cannot grow. */
		options.timer = test_perf_timer_next(m);
	}

	wlr_scene_output_commit(m->scene_output, &options);
	m->frame_count++;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(m->scene_output, &now);

	if (animations_running > 0 && !animation_clock_pinned) {
		/* The commit consumed the damage the animation produced, so the next
		 * frame has to be asked for: without this an animation stops at the
		 * frame it started on. The outputs are asked together — a window that
		 * moves to another one mid-animation would otherwise freeze there. A
		 * pinned clock changes nothing between frames, so the scenario that
		 * pinned it drives those frames itself. */
		wl_list_for_each(m2, &mons, link)
			wlr_output_schedule_frame(m2->wlr_output);
	}
}

void
requestdecorationmode(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_decoration_mode);
	if (c->surface.xdg->initialized)
		wlr_xdg_toplevel_decoration_v1_set_mode(c->decoration,
				WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
}

void
requeststartdrag(struct wl_listener *listener, void *data)
{
	struct wlr_seat_request_start_drag_event *event = data;

	if (wlr_seat_validate_pointer_grab_serial(seat, event->origin,
			event->serial))
		wlr_seat_start_pointer_drag(seat, event->drag, event->serial);
	else
		wlr_data_source_destroy(event->drag->source);
}

void
requestmonstate(struct wl_listener *listener, void *data)
{
	struct wlr_output_event_request_state *event = data;
	wlr_output_commit_state(event->output, event->state);
	updatemons(NULL, NULL);
}

void
requestmove(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, move);
	struct wlr_xdg_toplevel_move_event *event = data;
	struct wlr_surface *focus = seat->pointer_state.focused_surface;

	if (locked || cursor_mode != CurPressed || !c->mon || c->isfullscreen
			|| (!c->isfloating && c->mon->lt[c->mon->sellt]->arrange)
			|| !focus || wlr_surface_get_root_surface(focus) != client_surface(c)
			|| !wlr_seat_validate_pointer_grab_serial(event->seat->seat, focus, event->serial))
		return;
	beginmove(c);
}

void
resize(Client *c, struct wlr_box geo, int interact)
{
	struct wlr_box *bbox;
	uint32_t serial;

	if (!c->mon || !client_surface(c)->mapped)
		return;

	bbox = interact ? &sgeom : &c->mon->w;
	c->bw = client_decorated(c) ? borderpx : 0;
	client_set_bounds(c, geo.width, geo.height);
	c->geom = geo;
	applybounds(c, bbox);

	if ((serial = client_set_size(c, c->geom.width - 2 * c->bw,
			c->geom.height - 2 * c->bw)))
		c->resize_serial = serial;

	if (interact || (!c->resize_serial && wlr_box_equal(&c->geom, &c->current))) {
		c->resize_serial = 0;
		applygeom(c);
		return;
	}

	/* Until the transaction is applied, keep showing the current content
	 * instead of buffers with the new size at the old position. */
	if (c->resize_serial) {
		if (!c->snapshot && c->scene->node.enabled
				&& (c->snapshot = wlr_scene_node_snapshot(
					&c->scene_surface->node, c->scene, c)))
			wlr_scene_node_set_enabled(&c->scene_surface->node, 0);
		/* The scene graph doesn't send frame done events to hidden
		 * surfaces, but the client may be waiting for one to redraw */
		client_send_frame_done(c);
	}
	transactionschedule();
}

void
run(char *startup_cmd)
{
	int i;
	/* Add a Unix socket to the Wayland display. */
	const char *socket = wl_display_add_socket_auto(dpy);
	if (!socket)
		die("startup: display_add_socket_auto");
	setenv("WAYLAND_DISPLAY", socket, 1);

	/* Start the backend. This will enumerate outputs and inputs, become the DRM
	 * master, etc */
	if (!wlr_backend_start(backend))
		die("startup: backend_start");

	/* The control channel for automated testing: only if explicitly
	 * requested, never by default */
	if (getenv("DWL_TEST_CONTROL")) {
		test_control_init(dpy);
	}

	/* Now that the socket exists and the backend is started, run the autostart
	 * commands from the config, then the startup command given with -s.
	 * In test mode autostart is disabled: the wallpaper, dunst and sound
	 * from the config would end up in captures (and would make `kill_wallpaper` seem
	 * ineffective, because the background stays started by autostart). The tests
	 * start what they need themselves, through the control channel. */
	if (getenv("DWL_TEST_CONTROL")) {
		wlr_log(WLR_INFO, "test control: autostart disabled");
	} else {
		for (i = 0; i < (int)LENGTH(autostart) && autostart[i]; i++)
			run_autostart(autostart[i]);
	}

	/* Now that the socket exists and the backend is started, run the startup command */
	if (startup_cmd) {
		int piperw[2];
		if (pipe(piperw) < 0)
			die("startup: pipe:");
		if ((child_pid = fork()) < 0)
			die("startup: fork:");
		if (child_pid == 0) {
			setsid();
			dup2(piperw[0], STDIN_FILENO);
			close(piperw[0]);
			close(piperw[1]);
			execl("/bin/sh", "/bin/sh", "-c", startup_cmd, NULL);
			die("startup: execl:");
		}
		dup2(piperw[1], STDOUT_FILENO);
		close(piperw[1]);
		close(piperw[0]);
	}

	/* Mark stdout as non-blocking to avoid the startup script
	 * causing dwl to freeze when a user neither closes stdin
	 * nor consumes standard input in his startup script */

	if (fd_set_nonblock(STDOUT_FILENO) < 0)
		close(STDOUT_FILENO);

	printstatus();

	/* At this point the outputs are initialized, choose initial selmon based on
	 * cursor position, and set default cursor image */
	selmon = xytomon(cursor->x, cursor->y);

	/* TODO hack to get cursor to display in its initial location (100, 100)
	 * instead of (0, 0) and then jumping. Still may not be fully
	 * initialized, as the image/coordinates are not transformed for the
	 * monitor when displayed here */
	wlr_cursor_warp_closest(cursor, NULL, cursor->x, cursor->y);
	wlr_cursor_set_xcursor(cursor, cursor_mgr, "default");

	/* Run the Wayland event loop. This does not return until you exit the
	 * compositor. Starting the backend rigged up all of the necessary event
	 * loop configuration to listen to libinput events, DRM events, generate
	 * frame events at the refresh rate, and so on. */
	wl_display_run(dpy);
}

void
setcursor(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client provides a cursor image */
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	/* If we're "grabbing" the cursor, don't use the client's image, we will
	 * restore it after "grabbing" sending a leave event, followed by a enter
	 * event, which will result in the client requesting set the cursor surface */
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	/* This can be sent by any client, so we check to make sure this one
	 * actually has pointer focus first. If so, we can tell the cursor to
	 * use the provided surface as the cursor image. It will set the
	 * hardware cursor on the output that it's currently on and continue to
	 * do so as the cursor moves between outputs. */
	if (event->seat_client == seat->pointer_state.focused_client)
		wlr_cursor_set_surface(cursor, event->surface,
				event->hotspot_x, event->hotspot_y);
}

void
setcursorshape(struct wl_listener *listener, void *data)
{
	struct wlr_cursor_shape_manager_v1_request_set_shape_event *event = data;
	if (cursor_mode != CurNormal && cursor_mode != CurPressed)
		return;
	/* This can be sent by any client, so we check to make sure this one
	 * actually has pointer focus first. If so, we can tell the cursor to
	 * use the provided cursor shape. */
	if (event->seat_client == seat->pointer_state.focused_client)
		wlr_cursor_set_xcursor(cursor, cursor_mgr,
				wlr_cursor_shape_v1_name(event->shape));
}

void
setfloating(Client *c, int floating)
{
	c->isfloating = floating;

	update_client_decorations(c);

	if (!c->mon || !client_surface(c)->mapped)
		return;
	/* If in floating layout do not change the client's layer */
	if (c->mon->lt[c->mon->sellt]->arrange)
		arrange(c->mon);
	printstatus();
}

void
setfullscreen(Client *c, int fullscreen)
{
	int wasfullscreen = c->isfullscreen;

	c->isfullscreen = fullscreen;
	if (!c->mon || !client_surface(c)->mapped)
		return;
	c->bw = fullscreen ? 0 : borderpx;
	client_set_fullscreen(c, fullscreen);

	if (fullscreen) {
		/* The client's geometry may already be the fullscreen box by the time
		 * this request is handled: tile() sized it to fill the monitor, or the
		 * client committed a fullscreen-sized buffer (commitnotify -> resize()).
		 * Overwriting c->prev then would make the restore return to the
		 * fullscreen size instead of the geometry the window had before.
		 * Only capture prev when the window is not already covering the whole
		 * monitor, and only once: a second request while fullscreen has nothing
		 * new to save. */
		if (!wasfullscreen
				&& (c->geom.x != c->mon->m.x || c->geom.y != c->mon->m.y
				|| c->geom.width != c->mon->m.width
				|| c->geom.height != c->mon->m.height))
			c->prev = c->geom;
		resize(c, c->mon->m, 0);
	} else if (wasfullscreen) {
		/* restore previous size instead of arrange for floating windows since
		 * client positions are set by the user and cannot be recalculated */
		resize(c, c->prev, 0);
	}

	arrange(c->mon);
	printstatus();
}

void
setlayout(const Arg *arg)
{
	if (!selmon)
		return;
	if (!arg || !arg->v || arg->v != selmon->lt[selmon->sellt])
		selmon->sellt = selmon->pertag->sellts[selmon->pertag->curtag] ^= 1;
	if (arg && arg->v)
		selmon->lt[selmon->sellt] = selmon->pertag->ltidxs[selmon->pertag->curtag][selmon->sellt] = (Layout *)arg->v;
	strncpy(selmon->ltsymbol, selmon->lt[selmon->sellt]->symbol, LENGTH(selmon->ltsymbol));
	arrange(selmon);
	printstatus();
}

/* arg > 1.0 will set mfact absolutely */
void
setmfact(const Arg *arg)
{
	float f;

	if (!arg || !selmon || !selmon->lt[selmon->sellt]->arrange)
		return;
	f = arg->f < 1.0f ? arg->f + selmon->mfact : arg->f - 1.0f;
	if (f < 0.1 || f > 0.9)
		return;
	selmon->mfact = selmon->pertag->mfacts[selmon->pertag->curtag] = f;
	arrange(selmon);
}

void
setmon(Client *c, Monitor *m, uint32_t newtags)
{
	Monitor *oldmon = c->mon;

	if (oldmon == m) {
		/* Monitor unchanged, but tags may still need updating
		 * (e.g. when rules are re-applied after a late title) */
		if (newtags && newtags != c->tags) {
			c->tags = newtags;
			if (m)
				arrange(m);
		}
		return;
	}
	c->mon = m;
	if (!c->isfullscreen || wlr_box_empty(&c->prev))
		c->prev = c->geom;

	/* Scene graph sends surface leave/enter events on move and resize */
	if (oldmon)
		arrange(oldmon);
	if (m) {
		/* Make sure window actually overlaps with the monitor */
		resize(c, c->geom, 0);
		c->tags = newtags ? newtags : m->tagset[m->seltags]; /* assign tags of target monitor */
		setfullscreen(c, c->isfullscreen); /* This will call arrange(c->mon) */
		setfloating(c, c->isfloating);
	}
	focusclient(focustop(selmon), NULL, 1);
}

void
setmonoff(struct wlr_output *wlr_output, int off)
{
	char **name = monoff(wlr_output), **last;

	if (off && !name && (name = wl_array_add(&offmons, sizeof(*name)))) {
		if (!(*name = strdup(wlr_output->name)))
			offmons.size -= sizeof(*name);
	} else if (!off && name) {
		free(*name);
		last = (char **)((char *)offmons.data + offmons.size) - 1;
		*name = *last;
		offmons.size -= sizeof(*name);
	}
}

void
setpsel(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in dwl we always honor them
	 */
	struct wlr_seat_request_set_primary_selection_event *event = data;
	wlr_seat_set_primary_selection(seat, event->source, event->serial);
}

void
setsel(struct wl_listener *listener, void *data)
{
	/* This event is raised by the seat when a client wants to set the selection,
	 * usually when the user copies something. wlroots allows compositors to
	 * ignore such requests if they so choose, but in dwl we always honor them
	 */
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(seat, event->source, event->serial);
}

void
setup(void)
{
	int drm_fd, i, sig[] = {SIGCHLD, SIGINT, SIGTERM, SIGPIPE};
	struct sigaction sa = {.sa_flags = SA_RESTART, .sa_handler = handlesig};
	sigemptyset(&sa.sa_mask);

	for (i = 0; i < (int)LENGTH(sig); i++)
		sigaction(sig[i], &sa, NULL);

	wlr_log_init(log_level, NULL);

	/* The Wayland display is managed by libwayland. It handles accepting
	 * clients from the Unix socket, managing Wayland globals, and so on. */
	dpy = wl_display_create();
	wl_display_set_default_max_buffer_size(dpy, 1024 * 1024);
	event_loop = wl_display_get_event_loop(dpy);

	/* The backend is a wlroots feature which abstracts the underlying input and
	 * output hardware. The autocreate option will choose the most suitable
	 * backend based on the current environment, such as opening an X11 window
	 * if an X11 server is running. */
	if (!(backend = wlr_backend_autocreate(event_loop, &session)))
		die("couldn't create backend");
	wl_signal_add(&backend->events.destroy, &backend_destroy);

	/* Initialize the scene graph used to lay out windows */
	scene = wlr_scene_create();
	root_bg = wlr_scene_rect_create(&scene->tree, 0, 0, rootcolor);
	for (i = 0; i < NUM_LAYERS; i++)
		layers[i] = wlr_scene_tree_create(&scene->tree);
	drag_icon = wlr_scene_tree_create(&scene->tree);
	wlr_scene_node_place_below(&drag_icon->node, &layers[LyrBlock]->node);

	if (blur) {
		wlr_scene_set_blur_data(scene, blur_data.num_passes, (int)blur_data.radius,
			blur_data.noise, blur_data.brightness, blur_data.contrast, blur_data.saturation);
	}
	blur_xray_enabled = blur_xray;
	open_animation_ms = open_animation;

	/* Autocreates a renderer, either Pixman, GLES2 or Vulkan for us. The user
	 * can also specify a renderer using the WLR_RENDERER env var.
	 * The renderer is responsible for defining the various pixel formats it
	 * supports for shared memory, this configures that for clients. */
	if (!(drw = wlr_renderer_autocreate(backend)))
		die("couldn't create renderer");
	wl_signal_add(&drw->events.lost, &gpu_reset);

	/* Create shm, drm and linux_dmabuf interfaces by ourselves.
	 * The simplest way is to call:
	 *      wlr_renderer_init_wl_display(drw);
	 * but we need to create the linux_dmabuf interface manually to integrate it
	 * with wlr_scene. */
	wlr_renderer_init_wl_shm(drw, dpy);

	/* The dmabuf interface needs a device to describe in its feedback, and a
	 * software renderer on a machine without a DRM node has none: the
	 * renderer still advertises dmabuf texture formats, but
	 * wlr_linux_dmabuf_v1_create_with_renderer() returns NULL, and the scene
	 * would dereference it. Without the interface clients fall back to wl_shm,
	 * which is what a headless compositor on such a machine uses. */
	if ((drm_fd = wlr_renderer_get_drm_fd(drw)) >= 0 &&
			wlr_renderer_get_texture_formats(drw, WLR_BUFFER_CAP_DMABUF)) {
		wlr_drm_create(dpy, drw);
		wlr_scene_set_linux_dmabuf_v1(scene,
				wlr_linux_dmabuf_v1_create_with_renderer(dpy, 5, drw));
	}

	if (drm_fd >= 0 && drw->features.timeline && backend->features.timeline)
		wlr_linux_drm_syncobj_manager_v1_create(dpy, 1, drm_fd);

	/* Autocreates an allocator for us.
	 * The allocator is the bridge between the renderer and the backend. It
	 * handles the buffer creation, allowing wlroots to render onto the
	 * screen */
	if (!(alloc = wlr_allocator_autocreate(backend, drw)))
		die("couldn't create allocator");

	/* This creates some hands-off wlroots interfaces. The compositor is
	 * necessary for clients to allocate surfaces and the data device manager
	 * handles the clipboard. Each of these wlroots interfaces has room for you
	 * to dig your fingers in and play with their behavior if you want. Note that
	 * the clients cannot set the selection directly without compositor approval,
	 * see the setsel() function. */
	compositor = wlr_compositor_create(dpy, 6, drw);
	wlr_subcompositor_create(dpy);
	wlr_data_device_manager_create(dpy);
	wlr_export_dmabuf_manager_v1_create(dpy);
	wlr_screencopy_manager_v1_create(dpy);
	wlr_ext_image_copy_capture_manager_v1_create(dpy, 1);
	wlr_ext_output_image_capture_source_manager_v1_create(dpy, 1);
	wlr_data_control_manager_v1_create(dpy);
	wlr_ext_data_control_manager_v1_create(dpy, 1);
	wlr_primary_selection_v1_device_manager_create(dpy);
	wlr_viewporter_create(dpy);
	wlr_single_pixel_buffer_manager_v1_create(dpy);
	wlr_fractional_scale_manager_v1_create(dpy, 1);
	wlr_presentation_create(dpy, backend, 2);
	wlr_alpha_modifier_v1_create(dpy);

	/* Initializes the interface used to implement urgency hints */
	activation = wlr_xdg_activation_v1_create(dpy);
	wl_signal_add(&activation->events.request_activate, &request_activate);

	wlr_scene_set_gamma_control_manager_v1(scene, wlr_gamma_control_manager_v1_create(dpy));

	power_mgr = wlr_output_power_manager_v1_create(dpy);
	wl_signal_add(&power_mgr->events.set_mode, &output_power_mgr_set_mode);

	/* Creates an output layout, which is a wlroots utility for working with an
	 * arrangement of screens in a physical layout. */
	output_layout = wlr_output_layout_create(dpy);
	wl_signal_add(&output_layout->events.change, &layout_change);

    wlr_xdg_output_manager_v1_create(dpy, output_layout);

	/* Configure a listener to be notified when new outputs are available on the
	 * backend. */
	wl_list_init(&mons);
	wl_signal_add(&backend->events.new_output, &new_output);

	/* Set up our client lists, the xdg-shell and the layer-shell. The xdg-shell is a
	 * Wayland protocol which is used for application windows. For more
	 * detail on shells, refer to the article:
	 *
	 * https://drewdevault.com/2018/07/29/Wayland-shells.html
	 */
	wl_list_init(&clients);
	wl_list_init(&fstack);

	transaction_timer = wl_event_loop_add_timer(event_loop, transactiontimeout, NULL);
	wl_array_init(&ghosts);
	wl_array_init(&offmons);

	xdg_shell = wlr_xdg_shell_create(dpy, 6);
	wl_signal_add(&xdg_shell->events.new_toplevel, &new_xdg_toplevel);
	wl_signal_add(&xdg_shell->events.new_popup, &new_xdg_popup);

	layer_shell = wlr_layer_shell_v1_create(dpy, 4);
	wl_signal_add(&layer_shell->events.new_surface, &new_layer_surface);

	idle_notifier = wlr_idle_notifier_v1_create(dpy);

	idle_inhibit_mgr = wlr_idle_inhibit_v1_create(dpy);
	wl_signal_add(&idle_inhibit_mgr->events.new_inhibitor, &new_idle_inhibitor);

	session_lock_mgr = wlr_session_lock_manager_v1_create(dpy);
	wl_signal_add(&session_lock_mgr->events.new_lock, &new_session_lock);
	locked_bg = wlr_scene_rect_create(layers[LyrBlock], sgeom.width, sgeom.height,
			(float [4]){0.1f, 0.1f, 0.1f, 1.0f});
	wlr_scene_node_set_enabled(&locked_bg->node, 0);

	foreign_toplevel_list = wlr_ext_foreign_toplevel_list_v1_create(dpy,1);
	ext_foreign_toplevel_image_capture_source_manager_v1 =
            wlr_ext_foreign_toplevel_image_capture_source_manager_v1_create(dpy, 1);
	wl_signal_add(&ext_foreign_toplevel_image_capture_source_manager_v1->events.capture_request,
			&new_foreign_toplevel_capture_request);

	/* Use decoration protocols to negotiate server-side decorations */
	wlr_server_decoration_manager_set_default_mode(
			wlr_server_decoration_manager_create(dpy),
			WLR_SERVER_DECORATION_MANAGER_MODE_SERVER);
	xdg_decoration_mgr = wlr_xdg_decoration_manager_v1_create(dpy, 2);
	wl_signal_add(&xdg_decoration_mgr->events.new_toplevel_decoration, &new_xdg_decoration);

	pointer_constraints = wlr_pointer_constraints_v1_create(dpy);
	wl_signal_add(&pointer_constraints->events.new_constraint, &new_pointer_constraint);

	relative_pointer_mgr = wlr_relative_pointer_manager_v1_create(dpy);

	/*
	 * Creates a cursor, which is a wlroots utility for tracking the cursor
	 * image shown on screen.
	 */
	cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(cursor, output_layout);

	/* Creates an xcursor manager, another wlroots utility which loads up
	 * Xcursor themes to source cursor images from and makes sure that cursor
	 * images are available at all scale factors on the screen (necessary for
	 * HiDPI support). Scaled cursors will be loaded with each output. */
	cursor_mgr = wlr_xcursor_manager_create(cursor_theme, atoi(cursor_size));
	setenv("XCURSOR_SIZE", cursor_size, 1);
	if (cursor_theme)
		setenv("XCURSOR_THEME", cursor_theme, 1);
	else
		unsetenv("XCURSOR_THEME");

	/*
	 * wlr_cursor *only* displays an image on screen. It does not move around
	 * when the pointer moves. However, we can attach input devices to it, and
	 * it will generate aggregate events for all of them. In these events, we
	 * can choose how we want to process them, forwarding them to clients and
	 * moving the cursor around. More detail on this process is described in
	 * https://drewdevault.com/2018/07/17/Input-handling-in-wlroots.html
	 *
	 * And more comments are sprinkled throughout the notify functions above.
	 */
	wl_signal_add(&cursor->events.motion, &cursor_motion);
	wl_signal_add(&cursor->events.motion_absolute, &cursor_motion_absolute);
	wl_signal_add(&cursor->events.button, &cursor_button);
	wl_signal_add(&cursor->events.axis, &cursor_axis);
	wl_signal_add(&cursor->events.frame, &cursor_frame);

	cursor_shape_mgr = wlr_cursor_shape_manager_v1_create(dpy, 1);
	wl_signal_add(&cursor_shape_mgr->events.request_set_shape, &request_set_cursor_shape);

	/*
	 * Configures a seat, which is a single "seat" at which a user sits and
	 * operates the computer. This conceptually includes up to one keyboard,
	 * pointer, touch, and drawing tablet device. We also rig up a listener to
	 * let us know when new input devices are available on the backend.
	 */
	wl_signal_add(&backend->events.new_input, &new_input_device);
	virtual_keyboard_mgr = wlr_virtual_keyboard_manager_v1_create(dpy);
	wl_signal_add(&virtual_keyboard_mgr->events.new_virtual_keyboard,
			&new_virtual_keyboard);
	virtual_pointer_mgr = wlr_virtual_pointer_manager_v1_create(dpy);
    wl_signal_add(&virtual_pointer_mgr->events.new_virtual_pointer,
            &new_virtual_pointer);

	seat = wlr_seat_create(dpy, "seat0");
	wl_signal_add(&seat->events.request_set_cursor, &request_cursor);
	wl_signal_add(&seat->events.request_set_selection, &request_set_sel);
	wl_signal_add(&seat->events.request_set_primary_selection, &request_set_psel);
	wl_signal_add(&seat->events.request_start_drag, &request_start_drag);
	wl_signal_add(&seat->events.start_drag, &start_drag);

	kb_group = createkeyboardgroup();
	wl_list_init(&kb_group->destroy.link);

	output_mgr = wlr_output_manager_v1_create(dpy);
	wl_signal_add(&output_mgr->events.apply, &output_mgr_apply);
	wl_signal_add(&output_mgr->events.test, &output_mgr_test);

	input_method_manager = wlr_input_method_manager_v2_create(dpy);
	text_input_manager = wlr_text_input_manager_v3_create(dpy);
	input_method_relay = input_method_relay_create();

	/* Make sure XWayland clients don't connect to the parent X server,
	 * e.g when running in the x11 backend or the wayland backend and the
	 * compositor has Xwayland support */
	unsetenv("DISPLAY");
#ifdef XWAYLAND
	/*
	 * Initialise the XWayland X server.
	 * It will be started when the first X client is started.
	 */
	if ((xwayland = wlr_xwayland_create(dpy, compositor, 1))) {
		wl_signal_add(&xwayland->events.ready, &xwayland_ready);
		wl_signal_add(&xwayland->events.new_surface, &new_xwayland_surface);

		setenv("DISPLAY", xwayland->display_name, 1);
	} else {
		fprintf(stderr, "failed to setup XWayland X server, continuing without it\n");
	}
#endif
}

void
spawn(const Arg *arg)
{
	if (fork() == 0) {
		dup2(STDERR_FILENO, STDOUT_FILENO);
		setsid();
		execvp(((char **)arg->v)[0], (char **)arg->v);
		die("dwl: execvp %s failed:", ((char **)arg->v)[0]);
	}
}

void
startdrag(struct wl_listener *listener, void *data)
{
	struct wlr_drag *drag = data;

	wl_signal_add(&drag->events.destroy, &drag_destroy);
	if (drag->icon)
		drag->icon->data = &wlr_scene_drag_icon_create(drag_icon, drag->icon)->node;
}

void
tag(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (!sel || (arg->ui & TAGMASK) == 0)
		return;

	sel->tags = arg->ui & TAGMASK;
	focusclient(focustop(selmon), NULL, 1);
	arrange(selmon);
	printstatus();
}

void
tagmon(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		setmon(sel, dirtomon(arg->i), 0);
}

void
tile(Monitor *m)
{
	int i, n = 0, mw, my, ty, g;
	struct wlr_box w;
	Client *c;

	wl_list_for_each(c, &clients, link)
		if (VISIBLEON(c, m) && !c->isfloating && !c->isfullscreen)
			n++;
	if (n == 0)
		return;

	/* The usable area, shrunk by the outer gaps */
	w = m->w;
	// if (any_out_gaps()) {
		w.x += out_gaps[3];
		w.y += out_gaps[0];
		w.width -= out_gaps[1] + out_gaps[3];
		w.height -= out_gaps[0] + out_gaps[2];
	// }

	g = (n == 1) ? 0 : gaps;
	if (n > m->nmaster)
		mw = m->nmaster ? (int)roundf(w.width * m->mfact) : 0;
	else
		mw = w.width;
	i = my = ty = 0;
	wl_list_for_each(c, &clients, link) {
		if (!VISIBLEON(c, m) || c->isfloating || c->isfullscreen)
			continue;
		if (i < m->nmaster) {
			resize(c, (struct wlr_box){.x = w.x, .y = w.y + my, .width = mw - g,
				.height = (w.height - my) / (MIN(n, m->nmaster) - i)}, 0);
			my += c->geom.height + g;
		} else {
			resize(c, (struct wlr_box){.x = w.x + mw, .y = w.y + ty,
				.width = w.width - mw, .height = (w.height - ty) / (n - i)}, 0);
			ty += c->geom.height + g;
		}
		i++;
	}
}

void
togglefloating(const Arg *arg)
{
	Client *sel = focustop(selmon);
	/* return if fullscreen */
	if (sel && !sel->isfullscreen)
		setfloating(sel, !sel->isfloating);
}

void
togglefullscreen(const Arg *arg)
{
	Client *sel = focustop(selmon);
	if (sel)
		setfullscreen(sel, !sel->isfullscreen);
}

void
toggletag(const Arg *arg)
{
	uint32_t newtags;
	Client *sel = focustop(selmon);
	if (!sel || !(newtags = sel->tags ^ (arg->ui & TAGMASK)))
		return;

	sel->tags = newtags;
	focusclient(focustop(selmon), NULL, 1);
	arrange(selmon);
	printstatus();
}

void
toggleview(const Arg *arg)
{
	uint32_t newtagset;
	size_t i;
	if (!(newtagset = selmon ? selmon->tagset[selmon->seltags] ^ (arg->ui & TAGMASK) : 0))
		return;

	if (newtagset == (uint32_t)~0) {
		selmon->pertag->prevtag = selmon->pertag->curtag;
		selmon->pertag->curtag = 0;
	}

	/* test if the user did not select the same tag */
	if (!(newtagset & 1 << (selmon->pertag->curtag - 1))) {
		selmon->pertag->prevtag = selmon->pertag->curtag;
		for (i = 0; !(newtagset & 1 << i); i++) ;
		selmon->pertag->curtag = i + 1;
	}

	/* apply settings for this view */
	selmon->nmaster = selmon->pertag->nmasters[selmon->pertag->curtag];
	selmon->mfact = selmon->pertag->mfacts[selmon->pertag->curtag];
	selmon->sellt = selmon->pertag->sellts[selmon->pertag->curtag];
	selmon->lt[selmon->sellt] = selmon->pertag->ltidxs[selmon->pertag->curtag][selmon->sellt];
	selmon->lt[selmon->sellt^1] = selmon->pertag->ltidxs[selmon->pertag->curtag][selmon->sellt^1];

	selmon->tagset[selmon->seltags] = newtagset;
	focusclient(focustop(selmon), NULL, 1);
	arrange(selmon);
	printstatus();
}

void
transactionapply(void)
{
	struct wlr_scene_node **ghost;
	Client *c, *p;
	Monitor *m;

	wl_event_source_timer_update(transaction_timer, 0);
	transaction_waiting = 0;

	wl_array_for_each(ghost, &ghosts)
		wlr_scene_node_destroy(*ghost);
	ghosts.size = 0;

	wl_list_for_each(c, &clients, link) {
		if (c->resize_serial)
			c->late_serial = c->resize_serial;
		c->resize_serial = 0;
		if (!c->mon)
			continue;
		if (c->mon->wlr_output->enabled)
			wlr_scene_node_set_enabled(&c->scene->node, VISIBLEON(c, c->mon));
		applygeom(c);
	}

	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled)
			wlr_scene_node_set_enabled(&m->fullscreen_bg->node,
					(c = focustop(m)) && (c->isfullscreen
					|| ((p = client_get_parent(c)) && p->isfullscreen)));
	}

	motionnotify(0, NULL, 0, 0, 0, 0);
	checkidleinhibitor(NULL);
}

void
transactioncheck(void *data)
{
	Client *c;

	transaction_idle = NULL;

	/* Hidden clients don't have to redraw before the layout is shown */
	wl_list_for_each(c, &clients, link) {
		if (c->resize_serial && VISIBLEON(c, c->mon) && c->mon->wlr_output->enabled) {
			if (!transaction_waiting) {
				/* Don't restart the timer on updates of the pending
				 * layout, so the delay is bounded */
				wl_event_source_timer_update(transaction_timer, TRANSACTION_TIMEOUT);
				transaction_waiting = 1;
			}
			return;
		}
	}

	transactionapply();
}

void
transactioncommit(Client *c, int ready)
{
	if (c->resize_serial && ready) {
		c->resize_serial = 0;
		transactionschedule();
	} else if (c->snapshot) {
		/* This buffer is not shown, let the client draw again */
		client_send_frame_done(c);
	}
}

void
transactionschedule(void)
{
	if (!transaction_idle)
		transaction_idle = wl_event_loop_add_idle(event_loop, transactioncheck, NULL);
}

int
transactiontimeout(void *data)
{
	transactionapply();
	return 0;
}

void
unlocksession(struct wl_listener *listener, void *data)
{
	SessionLock *lock = wl_container_of(listener, lock, unlock);
	destroylock(lock, 1);
}

void
unmaplayersurfacenotify(struct wl_listener *listener, void *data)
{
	LayerSurface *l = wl_container_of(listener, l, unmap);
	struct wl_list *prev = l->link.prev;

	l->mapped = 0;
	wlr_scene_node_set_enabled(&l->scene->node, 0);
	/* Arrange the others without this surface: wlroots forgets its configures
	 * right after unmapping it, so it couldn't acknowledge one sent now */
	wl_list_remove(&l->link);
	if (l->layer_surface->output && (l->mon = l->layer_surface->output->data)) {
		/* The backdrop is gone: the cached blur still holds it */
		mark_optimized_blur_dirty(l->layer_surface);
		arrangelayers(l->mon);
	}
	wl_list_insert(prev, &l->link);
	if (l->layer_surface->surface == seat->keyboard_state.focused_surface)
		focusclient(focustop(selmon), NULL, 1);
	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
unmapnotify(struct wl_listener *listener, void *data)
{
	/* Called when the surface is unmapped, and should no longer be shown. */
	Client *c = wl_container_of(listener, c, unmap);
	struct wlr_scene_node *ghost, **slot;
	/* Leaves the `clients` list, so applygeom() will no longer run for it */
		test_geom_aborted(c);
	/* The window is going away: the slot goes with it, before anything copies
	 * the node (snapshot) and the client leaves the list this walks */
	open_animation_stop(c);
	if (c == grabc) {
		cursor_mode = CurNormal;
		grabc = NULL;
	}
	if (c == focused_client)
		focused_client = NULL;

	if (!client_is_unmanaged(c)) {
		/* Keep showing the client until the transaction rearranging the
		 * remaining ones is applied, to not show a gap */
		if ((ghost = wlr_scene_node_snapshot(&c->scene->node,
				c->scene->node.parent, NULL))) {
			if ((slot = wl_array_add(&ghosts, sizeof(ghost))))
				*slot = ghost;
			else
				wlr_scene_node_destroy(ghost);
			transactionschedule();
		}
		wl_list_remove(&c->link);
		setmon(c, NULL, 0);
		wl_list_remove(&c->flink);
	} else if (client_wants_focus(c)) {
		focusclient(focustop(selmon), NULL, 1);
	}

	if (c->foreign_toplevel_handle) {
		wlr_ext_foreign_toplevel_handle_v1_destroy(c->foreign_toplevel_handle);
		c->foreign_toplevel_handle = NULL;
	}
	wlr_scene_node_destroy(&c->image_capture_scene->tree.node);
	c->image_capture_scene = NULL;
	c->image_capture_source = NULL;
	c->image_capture_tree = NULL;
	wlr_scene_node_destroy(&c->scene->node);
	client_surface(c)->data = NULL;
	c->snapshot = NULL;
	c->resize_serial = c->late_serial = 0;
	c->current = (struct wlr_box){0};
	printstatus();
	motionnotify(0, NULL, 0, 0, 0, 0);
}

void
updatemons(struct wl_listener *listener, void *data)
{
	/*
	 * Called whenever the output layout changes: adding or removing a
	 * monitor, changing an output's mode or position, etc. This is where
	 * the change officially happens and we update geometry, window
	 * positions, focus, and the stored configuration in wlroots'
	 * output-manager implementation.
	 */
	struct wlr_output_configuration_v1 *config
			= wlr_output_configuration_v1_create();
	Client *c;
	LayerSurface *l, *tmp;
	struct wlr_output_configuration_head_v1 *config_head;
	Monitor *m;
	struct wlr_box old;
	size_t i;

	/* First remove from the layout the disabled monitors */
	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled)
			continue;
		config_head = wlr_output_configuration_head_v1_create(config, m->wlr_output);
		config_head->state.enabled = 0;
		if (m->asleep)
			continue;

		/* Remove this output from the layout to avoid cursor enter inside it */
		wlr_output_layout_remove(output_layout, m->wlr_output);
		/* Its layer surfaces would stay where they are in the layout */
		for (i = 0; i < LENGTH(m->layers); i++) {
			wl_list_for_each_safe(l, tmp, &m->layers[i], link)
				wlr_layer_surface_v1_destroy(l->layer_surface);
		}
		closemon(m);
		m->m = m->w = (struct wlr_box){0};
	}
	/* Insert outputs that need to */
	wl_list_for_each(m, &mons, link) {
		if (m->wlr_output->enabled
				&& !wlr_output_layout_get(output_layout, m->wlr_output))
			wlr_output_layout_add_auto(output_layout, m->wlr_output);
	}

	/* Now that we update the output layout we can get its box */
	wlr_output_layout_get_box(output_layout, NULL, &sgeom);

	wlr_scene_node_set_position(&root_bg->node, sgeom.x, sgeom.y);
	wlr_scene_rect_set_size(root_bg, sgeom.width, sgeom.height);

	/* Make sure the clients are hidden when dwl is locked */
	wlr_scene_node_set_position(&locked_bg->node, sgeom.x, sgeom.y);
	wlr_scene_rect_set_size(locked_bg, sgeom.width, sgeom.height);

	wl_list_for_each(m, &mons, link) {
		if (!m->wlr_output->enabled)
			continue;
		config_head = wlr_output_configuration_head_v1_create(config, m->wlr_output);

		/* Get the effective monitor geometry to use for surfaces */
		old = m->m;
		wlr_output_layout_get_box(output_layout, m->wlr_output, &m->m);
		m->w = m->m;
		wlr_scene_output_set_position(m->scene_output, m->m.x, m->m.y);

		wlr_scene_node_set_position(&m->fullscreen_bg->node, m->m.x, m->m.y);
		wlr_scene_rect_set_size(m->fullscreen_bg, m->m.width, m->m.height);

		if (blur) {
			wlr_scene_node_set_position(&m->blur_layer->node, m->m.x, m->m.y);
			wlr_scene_optimized_blur_set_size(m->blur_layer, m->m.width, m->m.height);
		}

		if (m->lock_surface) {
			struct wlr_scene_tree *scene_tree = m->lock_surface->surface->data;
			wlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);
			wlr_session_lock_surface_v1_configure(m->lock_surface, m->m.width, m->m.height);
		}

		/* Calculate the effective monitor geometry to use for clients */
		arrangelayers(m);
		/* Don't move clients to the left output when plugging monitors */
		arrange(m);
		/* make sure fullscreen clients have the right size, and that
		 * floating clients move with their monitor */
		wl_list_for_each(c, &clients, link) {
			if (c->mon != m)
				continue;
			if (c->isfullscreen)
				resize(c, m->m, 0);
			else if ((c->isfloating || !m->lt[m->sellt]->arrange) && !wlr_box_empty(&old)
					&& (m->m.x != old.x || m->m.y != old.y))
				resize(c, (struct wlr_box){.x = c->geom.x + m->m.x - old.x,
						.y = c->geom.y + m->m.y - old.y,
						.width = c->geom.width, .height = c->geom.height}, 0);
		}

		/* Try to re-set the gamma LUT when updating monitors,
		 * it's only really needed when enabling a disabled output, but meh. */
		m->gamma_lut_changed = 1;

		config_head->state.x = m->m.x;
		config_head->state.y = m->m.y;

		if (!selmon) {
			selmon = m;
		}
	}

	if (selmon && selmon->wlr_output->enabled) {
		wl_list_for_each(c, &clients, link) {
			if (!c->mon && client_surface(c)->mapped)
				setmon(c, selmon, c->tags);
		}
		focusclient(focustop(selmon), NULL, 1);
		if (selmon->lock_surface) {
			client_notify_enter(selmon->lock_surface->surface,
					wlr_seat_get_keyboard(seat));
			client_activate_surface(selmon->lock_surface->surface, 1);
		}
	}

	/* FIXME: figure out why the cursor image is at 0,0 after turning all
	 * the monitors on.
	 * Move the cursor image where it used to be. It does not generate a
	 * wl_pointer.motion event for the clients, it's only the image what it's
	 * at the wrong position after all. */
	wlr_cursor_move(cursor, NULL, 0, 0);

	wlr_output_manager_v1_set_configuration(output_mgr, config);
}

void
updatetitle(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_title);
	const char *appid, *title;
	const Rule *r;

	/* Titles often arrive late (and in steps), after the rules were applied:
	 * if the new title matches a title-based rule, apply the rules once.
	 * The rules_pending flag is latched: only the first title rule that hits
	 * triggers a re-apply, so ordinary title churn (a browser changing its
	 * title on every navigation) cannot keep re-applying the rules and
	 * manually moved clients are left alone. */
	appid = client_get_appid(c);
	title = client_get_title(c);
	if (c->rules_pending) {
		for (r = rules; r < END(rules); r++) {
			if (r->title && strstr(title, r->title)
					&& (!r->id || strstr(appid, r->id))) {
				applyrules(c); /* applyrules() clears rules_pending */
				break;
			}
		}
	}

	if (c == focustop(c->mon))
		printstatus();

	if (c->foreign_toplevel_handle) {
		struct wlr_ext_foreign_toplevel_handle_v1_state foreign_toplevel_state = {
			.app_id = client_get_appid(c),
			.title = client_get_title(c),
		};
		wlr_ext_foreign_toplevel_handle_v1_update_state(c->foreign_toplevel_handle,
				&foreign_toplevel_state);
	}
}

void
urgent(struct wl_listener *listener, void *data)
{
	struct wlr_xdg_activation_v1_request_activate_event *event = data;
	Client *c = NULL;
	toplevel_from_wlr_surface(event->surface, &c, NULL);
	if (!c || c == focustop(selmon))
		return;

	c->isurgent = 1;
	printstatus();

	if (client_surface(c)->mapped)
		update_client_decorations(c);
}

void
view(const Arg *arg)
{
	Arg a = *arg;
	size_t i, tmptag;

	if (!selmon)
		return;
	if ((a.ui & ~0) && (a.ui & TAGMASK) == selmon->tagset[selmon->seltags])
		/* pressing the tag we're already viewing: go back to previous tag */
		a.ui = 0;

	selmon->seltags ^= 1; /* toggle sel tagset */
if (a.ui & ~0) {
		selmon->tagset[selmon->seltags] = a.ui & TAGMASK;
		selmon->pertag->prevtag = selmon->pertag->curtag;

		if (a.ui == TAGMASK)
			selmon->pertag->curtag = 0;
		else {
			for (i = 0; !(a.ui & 1 << i); i++) ;
			selmon->pertag->curtag = i + 1;
		}
	} else {
		tmptag = selmon->pertag->prevtag;
		selmon->pertag->prevtag = selmon->pertag->curtag;
		selmon->pertag->curtag = tmptag;
	}

	selmon->nmaster = selmon->pertag->nmasters[selmon->pertag->curtag];
	selmon->mfact = selmon->pertag->mfacts[selmon->pertag->curtag];
	selmon->sellt = selmon->pertag->sellts[selmon->pertag->curtag];
	selmon->lt[selmon->sellt] = selmon->pertag->ltidxs[selmon->pertag->curtag][selmon->sellt];
	selmon->lt[selmon->sellt^1] = selmon->pertag->ltidxs[selmon->pertag->curtag][selmon->sellt^1];

	focusclient(focustop(selmon), NULL, 1);
	arrange(selmon);
	printstatus();
}

void
virtualkeyboard(struct wl_listener *listener, void *data)
{
	struct wlr_virtual_keyboard_v1 *kb = data;
	/* virtual keyboards shouldn't share keyboard group */
	KeyboardGroup *group = createkeyboardgroup();
	group->virtual_keyboard = &kb->keyboard;
	/* Set the keymap to match the group keymap */
	wlr_keyboard_set_keymap(&kb->keyboard, group->wlr_group->keyboard.keymap);
	LISTEN(&kb->keyboard.base.events.destroy, &group->destroy, destroykeyboardgroup);

	/* Add the new keyboard to the group */
	wlr_keyboard_group_add_keyboard(group->wlr_group, &kb->keyboard);
	wlr_seat_set_capabilities(seat, seat->capabilities | WL_SEAT_CAPABILITY_KEYBOARD);
}

void
virtualpointer(struct wl_listener *listener, void *data)
{
	struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
	struct wlr_input_device *device = &event->new_pointer->pointer.base;

	wlr_cursor_attach_input_device(cursor, device);
	if ((device->data = event->suggested_output))
		wlr_cursor_map_input_to_output(cursor, device, event->suggested_output);
	wlr_seat_set_capabilities(seat, seat->capabilities | WL_SEAT_CAPABILITY_POINTER);
}

Monitor *
xytomon(double x, double y)
{
	struct wlr_output *o = wlr_output_layout_output_at(output_layout, x, y);
	return o ? o->data : NULL;
}

void
xytonode(double x, double y, struct wlr_surface **psurface,
		Client **pc, LayerSurface **pl, double *nx, double *ny)
{
	struct wlr_scene_node *node;
	struct wlr_scene_surface *scene_surface;
	struct wlr_surface *surface = NULL;
	Client *c = NULL;
	int layer;

	for (layer = NUM_LAYERS - 1; !surface && !c && layer >= (locked ? LyrBlock : 0); layer--) {
		if (layer == LyrIMPopup ||
				!(node = wlr_scene_node_at(&layers[layer]->node, x, y, nx, ny))
				|| node->type != WLR_SCENE_NODE_BUFFER)
			continue;

		if ((scene_surface = wlr_scene_surface_try_from_buffer(
				wlr_scene_buffer_from_node(node))))
			surface = scene_surface->surface;
		else if (node->type == WLR_SCENE_NODE_RECT && node->data) {
			/* That rect is a client's own decoration (border or rounded
			 * border, the only rects carrying node->data). Keep the pointer on
			 * that client instead of clearing its focus: the surface-local
			 * coordinates are then outside the surface (negative at the screen
			 * edge), which clients scrolling or panning at their window edge
			 * act upon, instead of getting a leave event one pixel early. */
			c = node->data;
			surface = client_surface(c);
			if (nx) *nx = x - c->geom.x - c->bw;
			if (ny) *ny = y - c->geom.y - c->bw;
		} else /* snapshot of a client during a transaction */
			c = node->data;
	}

	if (psurface) *psurface = surface;
	if (pc) *pc = c;
	toplevel_from_wlr_surface(surface, pc, pl);
}

void
zoom(const Arg *arg)
{
	Client *c, *sel = focustop(selmon);

	if (!sel || !selmon || !selmon->lt[selmon->sellt]->arrange || sel->isfloating)
		return;

	/* Search for the first tiled window that is not sel, marking sel as
	 * NULL if we pass it along the way */
	wl_list_for_each(c, &clients, link) {
		if (VISIBLEON(c, selmon) && !c->isfloating) {
			if (c != sel)
				break;
			sel = NULL;
		}
	}

	/* Return if no other tiled window was found */
	if (&c->link == &clients)
		return;

	/* If we passed sel, move c to the front; otherwise, move sel to the
	 * front */
	if (!sel)
		sel = c;
	wl_list_remove(&sel->link);
	wl_list_insert(&clients, &sel->link);

	focusclient(sel, NULL, 1);
	arrange(selmon);
}

#ifdef XWAYLAND
void
activatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, activate);
	struct wlr_surface *surface = client_surface(c);

	/* Only "managed" windows can be activated */
	if (client_is_unmanaged(c))
		return;

	/* The X11 input focus goes with the keyboard focus: a client that
	 * doesn't have it is marked urgent, as with xdg-activation */
	if (c == focustop(selmon)) {
		wlr_xwayland_surface_activate(c->surface.xwayland, 1);
		return;
	}

	c->isurgent = 1;
	printstatus();

	if (surface && surface->mapped)
		client_set_border_color(c, urgentcolor);
}

void
associatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, associate);

	LISTEN(&client_surface(c)->events.commit, &c->commit, commitx11);
	LISTEN(&client_surface(c)->events.map, &c->map, mapnotify);
	LISTEN(&client_surface(c)->events.unmap, &c->unmap, unmapnotify);
}

void
commitx11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, commit);
	struct wlr_surface *surface = client_surface(c);

	transactioncommit(c, surface->current.width == c->geom.width - 2 * (int)c->bw
			&& surface->current.height == c->geom.height - 2 * (int)c->bw);
}

void
configurex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, configure);
	struct wlr_xwayland_surface_configure_event *event = data;
	if (!client_surface(c) || !client_surface(c)->mapped
			|| client_is_unmanaged(c) || !c->mon) {
		wlr_xwayland_surface_configure(c->surface.xwayland,
				event->x, event->y, event->width, event->height);
		return;
	}
	if (c->isfullscreen) {
		/* It keeps the whole monitor, and is told so */
		resize(c, c->mon->m, 0);
	} else if ((c->isfloating && c != grabc) || !c->mon->lt[c->mon->sellt]->arrange) {
		resize(c, (struct wlr_box){.x = event->x - c->bw,
				.y = event->y - c->bw, .width = event->width + c->bw * 2,
				.height = event->height + c->bw * 2}, 0);
	} else {
		arrange(c->mon);
	}
}

void
createnotifyx11(struct wl_listener *listener, void *data)
{
	struct wlr_xwayland_surface *xsurface = data;
	Client *c;

	/* Allocate a Client for this surface */
	c = xsurface->data = ecalloc(1, sizeof(*c));
	c->surface.xwayland = xsurface;
	c->rules_pending = 1;
	c->type = X11;
	c->bw = client_is_unmanaged(c) ? 0 : borderpx;
	c->id = ++test_client_id_counter;
	c->pid = xsurface->pid;
	test_client_created(c);


	/* Listen to the various events it can emit */
	LISTEN(&xsurface->events.associate, &c->associate, associatex11);
	LISTEN(&xsurface->events.destroy, &c->destroy, destroynotify);
	LISTEN(&xsurface->events.dissociate, &c->dissociate, dissociatex11);
	LISTEN(&xsurface->events.request_activate, &c->activate, activatex11);
	LISTEN(&xsurface->events.request_configure, &c->configure, configurex11);
	LISTEN(&xsurface->events.request_fullscreen, &c->fullscreen, fullscreennotify);
	LISTEN(&xsurface->events.set_geometry, &c->set_geometry, setgeometryx11);
	LISTEN(&xsurface->events.set_hints, &c->set_hints, sethints);
	LISTEN(&xsurface->events.set_title, &c->set_title, updatetitle);
}

void
dissociatex11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, dissociate);
	wl_list_remove(&c->commit.link);
	wl_list_remove(&c->map.link);
	wl_list_remove(&c->unmap.link);
}

void
setgeometryx11(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_geometry);

	if (!client_is_unmanaged(c) || !client_surface(c)
			|| !client_surface(c)->mapped)
		return;

	client_get_geometry(c, &c->geom);
	wlr_scene_node_set_position(&c->scene->node, c->geom.x, c->geom.y);
}

void
sethints(struct wl_listener *listener, void *data)
{
	Client *c = wl_container_of(listener, c, set_hints);
	struct wlr_surface *surface = client_surface(c);
	if (c == focustop(selmon) || client_is_unmanaged(c)
			|| !c->surface.xwayland->hints)
		return;

	c->isurgent = xcb_icccm_wm_hints_get_urgency(c->surface.xwayland->hints);
	printstatus();

	if (c->isurgent && surface && surface->mapped)
		client_set_border_color(c, urgentcolor);
}

void
xwaylandready(struct wl_listener *listener, void *data)
{
	struct wlr_xcursor *xcursor;

	/* assign the one and only seat */
	wlr_xwayland_set_seat(xwayland, seat);

	/* Set the default XWayland cursor to match the rest of dwl. */
	if ((xcursor = wlr_xcursor_manager_get_xcursor(cursor_mgr, "default", 1)))
		wlr_xwayland_set_cursor(xwayland, wlr_xcursor_image_get_buffer(xcursor->images[0]),
				xcursor->images[0]->hotspot_x, xcursor->images[0]->hotspot_y);
}
#endif

int
main(int argc, char *argv[])
{
	char *startup_cmd = NULL;
	int c;

	while ((c = getopt(argc, argv, "s:hdv")) != -1) {
		if (c == 's')
			startup_cmd = optarg;
		else if (c == 'd')
			log_level = WLR_DEBUG;
		else if (c == 'v')
			die("dwl " VERSION);
		else
			goto usage;
	}
	if (optind < argc)
		goto usage;

	/* Wayland requires XDG_RUNTIME_DIR for creating its communications socket */
	if (!getenv("XDG_RUNTIME_DIR"))
		die("XDG_RUNTIME_DIR must be set");
	setup();
	run(startup_cmd);
	cleanup();
	return EXIT_SUCCESS;

usage:
	die("Usage: %s [-v] [-d] [-s startup command]", argv[0]);
}

#include "patches.c"
#include "test-control.c"
