/*
 * Personal patches, included textually at the end of dwl.c (single translation
 * unit): statics, globals and config.h are all visible here. Keep the forward
 * declarations in dwl.c.
 */

void
applysizehints(Client *c, struct wlr_box *box)
{
	struct wlr_box min = {0}, max = {0};

	/* set minimum client size to 1 */
	box->width = MAX(1 + 2 * (int)c->bw, box->width);
	box->height = MAX(1 + 2 * (int)c->bw, box->height);

	if (c->isfullscreen)
		return;

	client_get_size_hints(c, &max, &min);
	box->width = MAX(min.width + 2 * (int)c->bw, box->width);
	box->height = MAX(min.height + 2 * (int)c->bw, box->height);
	/* Some clients set their max size to INT_MAX, which does not violate the
	 * protocol but it's unnecesary, as they can set their max size to zero. */
	if (max.width > 0 && 2 * (int)c->bw <= INT_MAX - max.width) /* Checks for overflow */
		box->width = MIN(max.width + 2 * (int)c->bw, box->width);
	if (max.height > 0 && 2 * (int)c->bw <= INT_MAX - max.height) /* Checks for overflow */
		box->height = MIN(max.height + 2 * (int)c->bw, box->height);
}

void
run_autostart(const char *cmd)
{
	pid_t pid;

	if ((pid = fork()) < 0)
		die("autostart: fork:");
	if (pid == 0) {
		setsid();
		execl("/bin/sh", "/bin/sh", "-c", cmd, NULL);
		die("autostart: execl:");
	}
	autostart_pids[autostart_pid_count++] = pid;
}

void
shiftview(const Arg *arg)
{
	Arg shifted;
	int seltags;

	if (!selmon)
		return;
	seltags = selmon->tagset[selmon->seltags];

	shifted.ui = arg->i > 0 ?
		seltags << arg->i | seltags >> (TAGCOUNT - arg->i) :
		seltags >> (-arg->i) | seltags << (TAGCOUNT + arg->i);

	view(&shifted);
}

void
tagfollow(const Arg *arg)
{
	if (!selmon)
		return;
	tag(arg);
	if ((arg->ui & TAGMASK) != selmon->tagset[selmon->seltags])
		view(arg);
}

/* Corner radii of a layer surface's own box (fuzzel, notifications, bars):
 * the outer window radius — layer surfaces have no border — but only for the
 * corners that do NOT sit on the output's edge: rounding there would cut a
 * notch of rootcolor into the screen, and a surface covering the whole output
 * (the wallpaper) then keeps no radius at all. The very same rule is used for
 * the surface's buffer and for its blur node, so the two always agree. Zero
 * corner_radius returns empty radii, i.e. no effect at all. */
static struct fx_corner_radii
layer_corner_radii(const struct wlr_box *box, const struct wlr_box *output_box)
{
	int top, right, bottom, left;

	if (corner_radius <= 0 || box == NULL || output_box == NULL
			|| box->width <= 0 || box->height <= 0)
		return corner_radii_none();

	/* Also true when the box extends past the output: an overhanging corner
	 * is at the edge as well */
	top = box->y > output_box->y;
	left = box->x > output_box->x;
	right = box->x + box->width < output_box->x + output_box->width;
	bottom = box->y + box->height < output_box->y + output_box->height;

	return corner_radii_new(
			top && left ? corner_radius : 0,
			top && right ? corner_radius : 0,
			bottom && right ? corner_radius : 0,
			bottom && left ? corner_radius : 0);
}

/*
 * Applied on every frame to the buffers of a client: the inner corner radius to
 * all of them, the opacity and the blur transparency mask to the client's own
 * one. Doing it here means buffers that are created later (e.g. after a remap)
 * are decorated as well.
 */
void
output_configure_scene(struct wlr_scene_node *node, double scale)
{
	struct wlr_scene_node *_node;
	struct wlr_scene_surface *scene_surface;
	Client *c = NULL;

	if (!node->enabled) {
		return;
	}

	if (node->type == WLR_SCENE_NODE_BUFFER) {
		struct wlr_scene_buffer *buffer = wlr_scene_buffer_from_node(node);
		struct wlr_layer_surface_v1 *layer_surface;
		int lx, ly, lw, lh;

		scene_surface = wlr_scene_surface_try_from_buffer(buffer);
		if (!scene_surface)
			return;

		/* XDG popups (menus, tooltips): the blur node created in commitpopup
		 * is sized to the popup's own area — the geometry derived from the
		 * positioner — not to the popup's buffer. Firefox draws the menu in a
		 * subsurface and leaves the popup's surface with an empty or tiny
		 * placeholder buffer, so the popup buffer says nothing about the menu.
		 * For the same reason the blur gets no transparency mask here: masking
		 * it to that placeholder buffer would blank it out entirely. The
		 * popup's content is drawn over the blurred area. The blur's corner
		 * radius is set once when it is created in commitpopup(); only its size
		 * changes here, so it is left alone in this function. */
		{
			struct wlr_xdg_popup *popup =
				wlr_xdg_popup_try_from_wlr_surface(scene_surface->surface);
			if (popup) {
				struct wlr_scene_blur *pblur = popup->base->data;
				if (pblur) {
					int w = popup->current.geometry.width;
					int h = popup->current.geometry.height;
					if (w > 0 && h > 0) {
						wlr_scene_blur_set_size(pblur,
								(int)round(w * scale), (int)round(h * scale));
					} else {
						/* No geometry yet: use the popup's own buffer */
						wlr_scene_blur_set_size(pblur, buffer->dst_width,
								buffer->dst_height);
					}
				}
				return;
			}
		}

		/* Layer surfaces get the blur mask too, so the blur only appears where
		 * they have content, and their own box is rounded: they have no
		 * border, so the outer radius applies as it is (see
		 * layer_corner_radii for the edge rule). Only the surface's own
		 * buffer is rounded — a subsurface ends inside the box and a radius
		 * there would cut a notch in the middle of the panel — and the blur
		 * node behind it gets the same radii, so the blur does not stick out
		 * square behind the rounded corners. The mask is independent of the
		 * radius: it only marks where the surface has content, while the
		 * radii decide where the blur is drawn. */
		if ((layer_surface = wlr_layer_surface_v1_try_from_wlr_surface(scene_surface->surface))) {
			LayerSurface *l = layer_surface->data;
			if (l && scene_surface->surface == layer_surface->surface) {
				struct fx_corner_radii corners = corner_radii_none();
				if (wlr_scene_node_coords(node, &lx, &ly)) {
					lw = buffer->dst_width > 0 ? buffer->dst_width
							: scene_surface->surface->current.width;
					lh = buffer->dst_height > 0 ? buffer->dst_height
							: scene_surface->surface->current.height;
					corners = layer_corner_radii(&(struct wlr_box) {
							.x = lx, .y = ly,
							.width = lw, .height = lh,
					}, l->mon ? &l->mon->m : NULL);
				}
				wlr_scene_buffer_set_corner_radii(buffer, corners);
				if (l->blur) {
					wlr_scene_blur_set_corner_radii(l->blur, corners);
					if (blur_ignore_transparent)
						wlr_scene_blur_set_transparency_mask_source(l->blur, buffer);
				}
			}
			return;
		}

		if (toplevel_from_wlr_surface(scene_surface->surface, &c, NULL) < 0 || !c)
			return;

		/* The interior radii come from wlr_scene_tree_set_corner_radii()
		 * when the walk reaches the client's surface tree, so a buffer takes a
		 * corner only when it reaches both edges of that corner. */

		/* Opacity and the blur mask only apply to the client's own buffer, the
		 * subsurfaces are part of the client */
		if (scene_surface->surface != client_surface(c))
			return;

		if (opacity) {
			wlr_scene_buffer_set_opacity(buffer, c->opacity);
		}

		/* Use the client as a mask, so the blur is only drawn where the client
		 * has content (transparent spaces stay untouched) */
		if (blur_ignore_transparent && c->decor != NULL) {
			wlr_scene_blur_set_transparency_mask_source(
				wlr_scene_decoration_blur(c->decor), buffer);
		}
	} else if (node->type == WLR_SCENE_NODE_TREE) {
		struct wlr_scene_tree *tree = wl_container_of(node, tree, node);
		Client *owner = node->data;
		if (owner != NULL && owner->scene_surface == tree) {
			struct wlr_box box = {
				.x = 0, .y = 0,
				.width = owner->geom.width - 2 * (int)owner->bw,
				.height = owner->geom.height - 2 * (int)owner->bw,
			};
			wlr_scene_tree_set_corner_radii(tree, box,
				corner_radii_all(owner->radius));
		}
		wl_list_for_each(_node, &tree->children, link) {
			output_configure_scene(_node, scale);
		}
	}
}

int
in_shadow_ignore_list(const char *str)
{
	for (int i = 0; shadow_ignore_list[i] != NULL; i++) {
		if (strcmp(shadow_ignore_list[i], str) == 0) {
			return 1;
		}
	}
	return 0;
}

/* Whether any outer gap is set */
// int
// any_out_gaps(void)
// {
	// int i;

	// for (i = 0; i < 4; i++)
		// if (out_gaps[i])
			// return 1;
	// return 0;
// }

/* Whether the client is drawn with rounded corners and shadow. With the
 * "smart border", a lone tiled client is drawn without them */
int
client_decorated(Client *c)
{
	Client *w;
	int n = 0;

	/* A fullscreen client never gets borders, whatever else is on the
	 * monitor: with borderpx they would leave a one pixel ring at the screen
	 * edge that belongs to the border, not to the surface. */
	if (c->isfullscreen)
		return 0;

	if (!smart_border || c->isfloating || !c->mon)
		return 1;

	wl_list_for_each(w, &clients, link) {
		if (VISIBLEON(w, c->mon) && !w->isfloating && !w->isfullscreen)
			n++;
	}

	return n > 1;
}

/* Single entry point for everything drawn around/behind a client: border,
 * inner corner radius, shadow and blur. Called when its state, geometry or
 * the focus changes. The nodes are the client's wlr_scene_decoration, which
 * creates them once and places them from this state; what is left here is the
 * policy dwl owns: the colours, which window gets decorations at all, and the
 * two radii. */
void
update_client_decorations(Client *c)
{
	int focused, decorated, inner, shadow_enabled;
	struct wlr_scene_decoration_state state;

	if (client_is_unmanaged(c) || c->decor == NULL)
		return;

	focused = c->mon && focustop(c->mon) == c;
	decorated = client_decorated(c);

	/* The content's radius, and the one the border's own hole uses: the ring
	 * is the same arc, one border width further out (the decoration adds
	 * that itself, so it can keep the hole concentric) */
	inner = decorated && !(corner_radius_only_floating && !c->isfloating) && !c->isfullscreen
			? c->corner_radius : 0;
	c->radius = inner;

	shadow_enabled = shadow && decorated
			&& !(shadow_only_floating && !c->isfloating) && !c->isfullscreen
			&& !in_shadow_ignore_list(client_get_appid(c));

	state = (struct wlr_scene_decoration_state) {
		.box = c->geom,
		.border_width = c->bw,
		.corners = corner_radii_all(inner),
		/* A window with no border paints nothing around the content: the
		 * decoration reads NULL as "no border" and does not have to be told
		 * about a transparent colour, which would leave an opaque plate
		 * behind a border width of 0 */
		.border_color = decorated ? (c->isurgent ? urgentcolor
				: focused ? focuscolor : bordercolor) : NULL,
		.shadow_sigma = roundf(focused ? shadow_blur_sigma_focus
				: shadow_blur_sigma),
		.shadow_enabled = shadow_enabled,
		/* Tiled clients can sample the pre-rendered (optimized) background
		 * blur, floating ones blur what is actually behind them */
		.blur_enabled = blur,
		.blur_bottom_layer_only = !c->isfloating || blur_xray_enabled,
	};
	memcpy(state.shadow_color, focused ? shadow_color_focus : shadow_color,
		sizeof(state.shadow_color));

	wlr_scene_decoration_apply(c->decor, &state);

	if (opacity)
		c->opacity = focused ? opacity_active : opacity_inactive;
}

