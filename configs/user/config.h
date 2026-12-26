/* Taken from https://github.com/djpohly/dwl/issues/466 */
#define COLOR(hex)    { ((hex >> 24) & 0xFF) / 255.0f, \
                        ((hex >> 16) & 0xFF) / 255.0f, \
                        ((hex >> 8) & 0xFF) / 255.0f, \
                        (hex & 0xFF) / 255.0f }
/* appearance */
static const int sloppyfocus               = 0;  /* focus follows mouse */
static const int bypass_surface_visibility = 0;  /* 1 means idle inhibitors will disable idle tracking even if it's surface isn't visible  */
static const unsigned int borderpx         = 1;  /* border pixel of windows */
static const unsigned int snap             = 32; /* snap pixel */
static const float rootcolor[]             = COLOR(0x222222ff);
static const float bordercolor[]           = COLOR(0x444444ff);
static const float focuscolor[]            = COLOR(0x005577ff);
static const float urgentcolor[]           = COLOR(0xff0000ff);
/* This conforms to the xdg-protocol. Set the alpha to zero to restore the old behavior */
static const float fullscreen_bg[]         = {0.1f, 0.1f, 0.1f, 0.0f}; /* You can also use glsl colors */
static const char *cursor_theme            = "Qogir"; /* NULL = the default xcursor theme */
static const char cursor_size[]            = "24"; /* Make sure it's a valid integer, otherwise things will break */

static const int gaps = 5; /* gaps between windows */
static const float maxfloat = 0.8f; /* floating windows are capped to this fraction of the workarea on map */
static const int floatstep = 30; /* px each new floating window is offset down-right when several are open */

static const int opacity = 0; /* flag to enable opacity */
static const float opacity_inactive = 0.5;
static const float opacity_active = 1.0;

static const int shadow = 1; /* flag to enable shadow */
static const int shadow_only_floating = 1; /* only apply shadow to floating windows */
static const int shadow_layers = 1; /* shadow around layer surfaces (fuzzel, notifications, bars); 0 disables */
static const float shadow_color[4] = COLOR(0x000000ff);
static const float shadow_layers_color[4] = COLOR(0x00000060); /* shadow color for layer surfaces */
static const float shadow_color_focus[4] = COLOR(0xff0000ff);
static const int shadow_blur_sigma = 20;
static const int shadow_blur_sigma_focus = 40;
static const char *const shadow_ignore_list[] = { NULL }; /* list of app-id to ignore */

static const int corner_radius = 12; /* 0 disables corner_radius */
static const int corner_radius_only_floating = 0; /* only apply corner_radius to floating windows */
static const int smart_border = 1; /* no rounded corners and no shadow for a lone tiled client */

/* outer gaps between the windows and the edge of the screen: top, right, bottom, left */
static const int out_gaps[4] = {0, 0, 0, 0};

/* how long the open animation takes, in milliseconds; 0 disables it (the
 * window appears at once, as without the effects) */
static const int open_animation = 350;

static const int blur = 1; /* flag to enable blur */
static const int blur_xray = 0; /* flag to make transparent fs and floating windows display your background */
static const int blur_ignore_transparent = 1;
static const struct blur_data blur_data = {
	.radius = 5,
	.num_passes = 3,
	.noise = (float)0.02,
	.brightness = (float)1.0,
	.contrast = (float)0.9,
	.saturation = (float)1.0,
};

/* tagging - TAGCOUNT must be no greater than 31 */
#define TAGCOUNT (4)

/* logging */
static int log_level = WLR_ERROR;

static const Rule rules[] = {
	/* app_id             title                 tags mask     isfloating   monitor   instance */
	{"com.mitchellh.ghostty", NULL,             0,            1,           -1,       -1 },
	{ "broken",	          NULL,                 0,            1,           -1,       -1 },
	{ "wlroots",					     NULL,                 0,            1,           -1,       -1 },
	{ "xdg-desktop-portal-gtk", NULL,											0,            1,           -1,       -1 },
	{ "feh",													 NULL,																	0,            1,           -1,       -1 },
	{ "gimp",             NULL,									        0,            1,           -1,       -1 },
	{ "ai.storyteller.photocraft",NULL,         0,            1,           -1,       -1 },
	{ "file-",             NULL,                0,            1,           -1,       -1 },
	{ "librewolf",								NULL,                 0,												1,           -1,       -1 },
	{ "librewolf",								NULL,                 0,												0,           -1,        0 },
	{ "librewolf",								"LibreWolf Private Browsing",	  1 << 3,  0,						-1,       -1 },
	{ "zen",						        NULL,                 0,            1,           -1,       -1 },
 { "zen",												  NULL,                 0,            0,           -1,        0 },
 { "zen",														"Private Browsing",   1 << 3,							0,							    -1,       -1 },
	{ "zen-twilight",     NULL,                 0,            1,           -1,       -1 },
 { "zen-twilight",     NULL,                 0,            0,           -1,        0 },
 { "zen-twilight",     "Private Browsing",   1 << 3,       0,           -1,       -1 },
	{ "floorp",						     NULL,                 0,            1,           -1,       -1 },
 { "floorp",						     NULL,                 0,            0,           -1,        0 },
 { "floorp",											"Private Browsing",			1 << 3,       0,           -1,       -1 },
	{ "firefox",          NULL,                 0,            1,           -1,       -1 },
 { "firefox",          NULL,                 0,            0,           -1,        0 },
 { "firefox",          "Private Browsing",   1 << 3,       0,           -1,       -1 },
	{ "vivaldi",          NULL,                 0,            1,           -1,       -1 },
 { "vivaldi",          NULL,                 0,            0,           -1,        0 },
	{ "brave",	           NULL,                 0,            1,           -1,       -1 },
	{ "brave",		          NULL,                 0,            0,           -1,        0 },
 { "brave",												"New Private",				    1 << 3,       0,           -1,       -1 },
};

/* layout(s) */
static const Layout layouts[] = {
	/* symbol     arrange function */
	{ "[]=",      tile },
	{ "><>",      NULL },    /* no layout function means floating behavior */
	{ "[M]",      monocle },
};

/* monitors */
/* (x=-1, y=-1) is reserved as an "autoconfigure" monitor position indicator
 * WARNING: negative values other than (-1, -1) cause problems with Xwayland clients due to
 * https://gitlab.freedesktop.org/xorg/xserver/-/issues/899 */
static const MonitorRule monrules[] = {
   /* name        mfact  nmaster scale layout       rotate/reflect                x    y
    * example of a HiDPI laptop monitor:
    { "eDP-1",    0.5f,  1,      2,    &layouts[0], WL_OUTPUT_TRANSFORM_NORMAL,   -1,  -1 }, */
	{ NULL,       0.55f, 1,      1,    &layouts[0], WL_OUTPUT_TRANSFORM_NORMAL,   -1,  -1 },
	/* default monitor rule: can be changed but cannot be eliminated; at least one monitor rule must exist */
};

/* keyboard */
static const struct xkb_rule_names xkb_rules = {
	/* can specify fields: rules, model, layout, variant, options */
	/* example:
	.options = "ctrl:nocaps",
	*/
	.options = NULL,
};

static const int repeat_rate = 25;
static const int repeat_delay = 600;

/* Trackpad */
static const int tap_to_click = 1;
static const int tap_and_drag = 1;
static const int drag_lock = 1;
static const int natural_scrolling = 0;
static const int disable_while_typing = 1;
static const int left_handed = 0;
static const int middle_button_emulation = 0;
/* You can choose between:
LIBINPUT_CONFIG_SCROLL_NO_SCROLL
LIBINPUT_CONFIG_SCROLL_2FG
LIBINPUT_CONFIG_SCROLL_EDGE
LIBINPUT_CONFIG_SCROLL_ON_BUTTON_DOWN
*/
static const enum libinput_config_scroll_method scroll_method = LIBINPUT_CONFIG_SCROLL_2FG;

/* You can choose between:
LIBINPUT_CONFIG_CLICK_METHOD_NONE
LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS
LIBINPUT_CONFIG_CLICK_METHOD_CLICKFINGER
*/
static const enum libinput_config_click_method click_method = LIBINPUT_CONFIG_CLICK_METHOD_BUTTON_AREAS;

/* You can choose between:
LIBINPUT_CONFIG_SEND_EVENTS_ENABLED
LIBINPUT_CONFIG_SEND_EVENTS_DISABLED
LIBINPUT_CONFIG_SEND_EVENTS_DISABLED_ON_EXTERNAL_MOUSE
*/
static const uint32_t send_events_mode = LIBINPUT_CONFIG_SEND_EVENTS_ENABLED;

/* You can choose between:
LIBINPUT_CONFIG_ACCEL_PROFILE_FLAT
LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE
*/
static const enum libinput_config_accel_profile accel_profile = LIBINPUT_CONFIG_ACCEL_PROFILE_ADAPTIVE;
static const double accel_speed = 0.0;

/* You can choose between:
LIBINPUT_CONFIG_TAP_MAP_LRM -- 1/2/3 finger tap maps to left/right/middle
LIBINPUT_CONFIG_TAP_MAP_LMR -- 1/2/3 finger tap maps to left/middle/right
*/
static const enum libinput_config_tap_button_map button_map = LIBINPUT_CONFIG_TAP_MAP_LRM;

/* If you want to use the windows key for MODKEY, use WLR_MODIFIER_LOGO */
#define MODKEY WLR_MODIFIER_ALT
#define CTRL WLR_MODIFIER_CTRL
#define SHIFT WLR_MODIFIER_SHIFT
#define WIN WLR_MODIFIER_LOGO

#define TAGKEYS(KEY,TAG) \
	{ MODKEY,                    KEY,            view,            {.ui = 1 << TAG} }, \
	{ MODKEY|CTRL,															KEY,            toggleview,      {.ui = 1 << TAG} }, \
	{ MODKEY|WIN,																KEY,            tag,             {.ui = 1 << TAG} }, \
	{ MODKEY|CTRL|SHIFT,									KEY,												toggletag,							{.ui = 1 << TAG} }, \
	{ MODKEY|SHIFT,														KEY,				        tagfollow,       {.ui = 1 << TAG} }

/* helper for spawning shell commands in the pre dwm-5.0 fashion */
#define SHCMD(cmd) { .v = (const char*[]){ "/bin/sh", "-c", cmd, NULL } }

/* commands */
static const char *termcmd[] = { "kitty", "--single-instance", NULL };
static const char *menucmd[] = { "fuzzel", "--log-level=none", NULL };

/* autostart commands, run at startup (before the event loop); each is
 * forked individually, so no "&" is needed and they are killed on exit */
static const char *const autostart[] = {
	"(( $(wlr-randr | grep -c 'Enabled') > 1 )) && wlr-randr --output eDP-1 --off",
	"dunst", "sndfile-play ~/.config/sounds/girl-hey-ringtone.oga",
	/* "swaybg -i /path/to/wallpaper", */
	"wbg ~/.config/dwl/iron-man-chibi-ai-1920x1080-15024.jpg",
	NULL,
};

static const Key keys[] = {
	/* modifier                  key                  function          argument */
	{ MODKEY,                    XKB_KEY_Escape,      spawn,            {.v = menucmd} },
	{ MODKEY,																			 XKB_KEY_Return,      spawn,            {.v = termcmd} },
	{ MODKEY,                    XKB_KEY_j,           focusstack,       {.i = +1} },
	{ MODKEY,                    XKB_KEY_k,           focusstack,       {.i = -1} },
	{ MODKEY,                    XKB_KEY_i,           incnmaster,       {.i = +1} },
	{ MODKEY,                    XKB_KEY_d,           incnmaster,       {.i = -1} },
	{ MODKEY,                    XKB_KEY_h,           setmfact,         {.f = -0.05f} },
	{ MODKEY,                    XKB_KEY_l,           setmfact,         {.f = +0.05f} },
	{ MODKEY|CTRL,															XKB_KEY_Return,      zoom,             {0} },
	{ MODKEY,                    XKB_KEY_Tab,         view,             {0} },
	{ MODKEY,                    XKB_KEY_a,           shiftview,        {.i = -1} },
	{ MODKEY,                    XKB_KEY_semicolon,   shiftview,        {.i = 1} },
	{ CTRL|SHIFT,																XKB_KEY_x,											killclient,       {0} },
	{ MODKEY,                    XKB_KEY_t,           setlayout,        {.v = &layouts[0]} },
	{ MODKEY,                    XKB_KEY_f,           setlayout,        {.v = &layouts[1]} },
	{ MODKEY,                    XKB_KEY_m,           setlayout,        {.v = &layouts[2]} },
	{ MODKEY,                    XKB_KEY_space,       setlayout,        {0} },
	{ CTRL|SHIFT,																XKB_KEY_space,							togglefloating,   {0} },
	{ MODKEY,                    XKB_KEY_e,           togglefullscreen, {0} },
	{ MODKEY,                    XKB_KEY_0,           view,             {.ui = ~0} },
	{ MODKEY|SHIFT,														XKB_KEY_0,           tag,              {.ui = ~0} },
	{ MODKEY,                    XKB_KEY_comma,       focusmon,         {.i = WLR_DIRECTION_LEFT} },
	{ MODKEY,                    XKB_KEY_period,      focusmon,         {.i = WLR_DIRECTION_RIGHT} },
	{ MODKEY|SHIFT,														XKB_KEY_comma,       tagmon,           {.i = WLR_DIRECTION_LEFT} },
	{ MODKEY|SHIFT,														XKB_KEY_period,      tagmon,           {.i = WLR_DIRECTION_RIGHT} },
	TAGKEYS(                     XKB_KEY_1,           0),
	TAGKEYS(                     XKB_KEY_2,           1),
	TAGKEYS(                     XKB_KEY_3,           2),
	TAGKEYS(                     XKB_KEY_4,           3),
	{ MODKEY|SHIFT,														XKB_KEY_q,           quit,             {0} },
	{ 0,                XKB_KEY_XF86AudioRaiseVolume, spawn,									SHCMD("~/.config/dwl/vol up") },
	{ 0,                XKB_KEY_XF86AudioLowerVolume, spawn,									SHCMD("~/.config/dwl/vol down") },
	{ 0,                XKB_KEY_XF86AudioMute,        spawn,									SHCMD("systemctl suspend") },

	/* Ctrl-Alt-Backspace and Ctrl-Alt-Fx used to be handled by X server */
	{ WLR_MODIFIER_CTRL|WLR_MODIFIER_ALT,XKB_KEY_BackSpace, quit, {0} },
	/* Ctrl-Alt-Fx is used to switch to another VT, if you don't know what a VT is
	 * do not remove them.
	 */
#define CHVT(n) { WLR_MODIFIER_CTRL|WLR_MODIFIER_ALT,XKB_KEY_F##n, chvt, {.ui = (n)} }
	CHVT(1), CHVT(2), CHVT(3), CHVT(4), CHVT(5), CHVT(6),
	CHVT(7), CHVT(8), CHVT(9), CHVT(10), CHVT(11), CHVT(12),
};

static const Button buttons[] = {
	{ MODKEY, BTN_LEFT,   moveresize,     {.ui = CurMove} },
	{ MODKEY, BTN_MIDDLE, togglefloating, {0} },
	{ MODKEY, BTN_RIGHT,  moveresize,     {.ui = CurResize} },
};

static const Axis axes[] = {
	/* example of volume control:
	{ MODKEY, AxisUp,   spawn, SHCMD("volume-up_EXAMPLE") },
	{ MODKEY, AxisDown, spawn, SHCMD("volume-down_EXAMPLE") }, */
	{ 0, 0, NULL, {0} },
	/* does nothing, but the array cannot be empty */
};
