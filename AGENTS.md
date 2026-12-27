# AGENTS.md — dwl-wlrain: effects integration

Fork of dwl that consumes the wlroots from this project (`wlrain`) and tests it in
real conditions. This tree is the reference integration; it is feature-frozen.

## Base

- upstream: `wlroots-next` @ `ab62e27` (rebased 2026-12-20; previous base
  `v0.9-82` / `d3bea65`), working branch `cippp`.
- `cippp` also contains the compatibility with the wlroots 0.21 API of
  `wlrain` (this fork's library), so it builds directly against it and no
  installed wlroots is needed.
- the old scenefx variant is kept as the **tag** `scenefx-era` (memory,
  not built).

## Why dwl and not tinywl

dwl is the real consumer of the scene API (`wlr_scene_*`) and we need it to
test the effects in day-to-day conditions (tiling, borders, focus, layer shell).
Its purpose here is **to test wlrain**, not to be a product: that is why
the effects are written inline and as directly as possible.

## Build: wlroots from the subproject

`subprojects/wlroots` is a symlink to `../../wlrain` (the fork's own name for
it; the directory is still called `wlroots` in the project's older docs). `make`:

1. runs `meson setup subprojects/wlroots/build subprojects/wlroots
   -Dexamples=true -Dtests=true` if the config is missing (the same build
   directory that direct work in `wlroots/` also uses);
2. runs `ninja` there (`make wlroots`);
3. compiles `dwl.c` and links with `libwlrain-0.21.so` from that build.

`config.mk` puts `PKG_CONFIG_PATH` on
`subprojects/wlroots/build/meson-uninstalled` and requires `wlrain-0.21`; pkg-config
automatically finds the `-uninstalled.pc` variant. No installation is needed; the rpath
sends the loader to the build directory as well.

`dwl: | wlroots` is an *order-only* prerequisite: wlroots is rebuilt before
linking, but a change in wlroots does not force relinking of dwl (dynamic
library).

## Effects integration (inline in `dwl.c`)

dwl calls the scene-level API exposed by our wlroots — the effect calls sit next
to the upstream ones, and it never calls render pass API. Animations are part of
that: the open/close fade is `wlr_scene_node_set_animation_fade()` from
`wlr_scene.h`, so `dwl.c` holds no GLSL and does not include the renderer's
headers.

- **Transactions:** `resize()` does not write to the tree; geometry is applied in
  `applygeom()` (after client commits or `TRANSACTION_TIMEOUT` = 100 ms).
  `update_client_decorations()` is called **there**, not in `resize()`.
- **Corner radius:** `round_border` (a rect with `clipped_region` that cuts out
  the middle → ring of `bw` px) + `configure_client_buffers()` sets the radius only on
  buffers that touch a corner. With `corner_radius = 0` → upstream borders.
- **Blur:** node `c->blur` lowered to the base of the client's tree, only if
  `blur > 0`; visible only through translucent windows.
- **Layer surfaces:** `output_configure_scene()` rounds the layer buffer and
  gives the same corners to the blur node; wlrain's `fx_layer_corner_radii()`
  leaves square the corner that touches the output edge. Options
  `shadow_layers` / `shadow_layers_color`.
- **Wallpaper:** `wallpaper_cmd` in `config.h` (default `swaybg`); dwl draws
  only `rootcolor`.

### Pitfalls

- **Two configs, no `config.h` in this directory.** `dwl.c` includes
  `"config.h"`, which `-iquote configs/$(CONFIG)` resolves to
  `configs/user/config.h` (`make`) or `configs/test/config.h`
  (`make CONFIG=test`, what the harness builds itself). Never create a
  `dwl/config.h`: a quoted include finds the including file's directory first, so
  it would silently shadow the selected config (the Makefile refuses to build if
  it exists). The values the pixel assertions encode live in
  `configs/test/config.h` — its header lists the deliberate differences from
  `config.def.h`; adding an option to `config.def.h` means mirroring it there
  (the harness compares the two name lists before building and stops on drift).
- `borderpx` in `configs/test/config.h` must remain **1**: `border_ring_corner`
  checks pixel (104,104) on the arc, which with `borderpx = 4` falls outside the
  rounded corner and the test fails.
- The border and the client content share `corner_radius` (the border arc is one
  `bw` further out); there is no separate inner radius.
- Popups: `commitpopup` keeps the popup in `struct PopupCommit` (its own
  listener) — `wlr_surface::events.commit` is emitted with `data == NULL`.
- Popups: `applygeom()` recomputes `wlr_xdg_popup_unconstrain_from_box()`
  for the client's popups, with the same box as `commitpopup()`; otherwise an
  open menu stays at the position from before `move` and can go off-screen.
- Popups: a popup **cannot** have a layer-shell parent (xdg-shell requires
  toplevel/popup), so the `LayerShell` branch in `commitpopup()` is theoretical.
- The `optimized_blur` cache is invalidated on **any** change of the background
  (commit, unmap, destroy), not only on layer commit.

## Testing

Control channel, harness, scenarios, test client, determinism and
environment pitfalls are described in the test scripts under `tests/` and
`tools/`.

```bash
cd dwl
make tools/test_window              # the test client (once, or `make test-tools`)
./tools/test-harness run            # all scenarios, headless 1280x720
./tools/test-harness run --mode nested tests/scenarios-firefox/ff_corner_ring.yaml
```

Scenarios with Firefox need EGL (`software: false`) and nested mode.
The Firefox in `tools/` and the user's own browser are different instances: the
harness copies the profile to a temporary directory and stops only the instance
from this project.

**Do not touch the parent session:** filter by `DWL_TEST_CONTROL=1` /
`WAYLAND_DISPLAY` from `/proc/PID/environ`, never `pkill -x dwl`/`swaybg`.
