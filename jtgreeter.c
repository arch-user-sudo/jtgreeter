#define _GNU_SOURCE

#ifndef WLR_USE_UNSTABLE
#define WLR_USE_UNSTABLE 1
#endif

#include "wlroots.c"

#include <wayland-server-core.h>

#include <drm_fourcc.h>
#include <xkbcommon/xkbcommon.h>


#define _GNU_SOURCE
#include <cairo/cairo.h>
#include <pango/pangocairo.h>
#include <security/pam_appl.h>

#include <math.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define FONT_FAMILY_DEFAULT "Monospace"
/* Shared interface font from /etc/jt/fonts.conf, loaded by ui_init(). */
extern char jt_font_family[128];
#ifndef PI
#define PI 3.14159265358979323846
#endif

#define R_(h) ((((h) >> 16) & 0xFF) / 255.0)
#define G_(h) ((((h) >> 8) & 0xFF) / 255.0)
#define B_(h) (((h) & 0xFF) / 255.0)

#define C_BG        0x030303
#define C_FG        0xFFFFFF
#define C_DIM       0x8C8C8C
#define C_FAINT     0x5C5C5C
#define C_BORDER    0x404040
#define C_GREEN     0x66B366
#define C_RED       0xD05C5C

extern unsigned accent_rgb;
extern unsigned accent_hi_rgb;
extern unsigned accent_lo_rgb;
extern unsigned on_accent_rgb;
extern unsigned accent_base_rgb;
extern int rainbow_mode;
extern double rainbow_start;

/* Shared /etc/jt/rainbow.conf state.  These live at file scope (not as inline
 * statics) so both the greeter and lock loops see the same mtime snapshot. */
extern time_t rainbow_conf_sec;
extern long rainbow_conf_nsec;
extern off_t rainbow_conf_size;
int rainbow_load_default(void);
void rainbow_conf_snapshot(void);
int rainbow_poll_config(void);

#define C_ACCENT    accent_rgb
#define C_ACCENT_HI accent_hi_rgb
#define C_ACCENT_LO accent_lo_rgb
#define C_ON_ACCENT on_accent_rgb

enum { ALIGN_LEFT, ALIGN_CENTER, ALIGN_RIGHT };
enum { FIELD_USER = 0, FIELD_PASS = 1 };

#define UI_MAX_SESSIONS 16
struct ui_session {
	char key[64];
	char desktop[64];
	char name[96];
	char exec[384];
};

struct ui_state {
	char username[128];
	char password[128];
	char message[256];
	unsigned msg_color;
	bool msg_set;
	bool authenticating;
	bool success;
	int focus;
	double t0;
	struct ui_session sessions[UI_MAX_SESSIONS];
	int session_count;
	int session_index;
	bool session_menu;
};

static inline double ui_mono_sec(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static inline void ui_rgba(cairo_t *cr, unsigned hex, double a) {
	cairo_set_source_rgba(cr, R_(hex), G_(hex), B_(hex), a);
}

static inline void ui_rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
	double d = PI / 180.0;
	cairo_new_sub_path(cr);
	cairo_arc(cr, x + w - r, y + r, r, -90 * d, 0 * d);
	cairo_arc(cr, x + w - r, y + h - r, r, 0 * d, 90 * d);
	cairo_arc(cr, x + r, y + h - r, r, 90 * d, 180 * d);
	cairo_arc(cr, x + r, y + r, r, 180 * d, 270 * d);
	cairo_close_path(cr);
}

/* Explicit Pango font options override anything derived from the target
 * surface, so every glyph renders without antialiasing. */
static inline void ui_font_antialias_off(PangoLayout *l) {
	static cairo_font_options_t *opts;
	if (!opts) {
		opts = cairo_font_options_create();
		cairo_font_options_set_antialias(opts, CAIRO_ANTIALIAS_NONE);
	}
	pango_cairo_context_set_font_options(pango_layout_get_context(l), opts);
}

#define UI_FONT_CACHE 64
struct ui_font_ent { int key; PangoFontDescription *fd; };
static struct ui_font_ent ui_fonts[UI_FONT_CACHE];
static int ui_font_count;

static inline PangoFontDescription *ui_font_get(double size, int weight) {
	int key = (int)lround(size * 10.0) * 10000 + weight;
	for (int i = 0; i < ui_font_count; i++)
		if (ui_fonts[i].key == key)
			return ui_fonts[i].fd;
	PangoFontDescription *fd = pango_font_description_new();
	pango_font_description_set_family(fd, jt_font_family);
	pango_font_description_set_absolute_size(fd, size * PANGO_SCALE);
	pango_font_description_set_weight(fd, (PangoWeight)weight);
	if (ui_font_count < UI_FONT_CACHE) {
		ui_fonts[ui_font_count].key = key;
		ui_fonts[ui_font_count].fd = fd;
		ui_font_count++;
	}
	return fd;
}

static inline void ui_text(cairo_t *cr, const char *text, double size, int weight,
		unsigned hex, double alpha, double x, double y, int align) {
	if (!text || !*text) return;
	PangoLayout *l = pango_cairo_create_layout(cr);
	ui_font_antialias_off(l);
	pango_layout_set_font_description(l, ui_font_get(size, weight));
	pango_layout_set_text(l, text, -1);
	PangoRectangle logical;
	pango_layout_get_pixel_extents(l, NULL, &logical);
	double tx = x;
	if (align == ALIGN_CENTER) tx -= logical.width / 2.0;
	else if (align == ALIGN_RIGHT) tx -= logical.width;
	cairo_move_to(cr, tx, y);
	ui_rgba(cr, hex, alpha);
	pango_cairo_show_layout(cr, l);
	g_object_unref(l);
}

static inline int accent_hex_nibble(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return 10 + c - 'a';
	if (c >= 'A' && c <= 'F') return 10 + c - 'A';
	return -1;
}
static inline int accent_parse(const char *s, unsigned *out) {
	if (!s) return 0;
	if (s[0] == '#') s++;
	if (strlen(s) != 6) return 0;
	unsigned v = 0;
	for (int i = 0; i < 6; i++) {
		int n = accent_hex_nibble(s[i]);
		if (n < 0) return 0;
		v = (v << 4) | (unsigned)n;
	}
	*out = v; return 1;
}
static inline double accent_linear_channel(unsigned channel) {
	double c = channel / 255.0;
	return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}
static inline double accent_luminance(unsigned rgb) {
	return 0.2126 * accent_linear_channel((rgb >> 16) & 0xFF) +
	       0.7152 * accent_linear_channel((rgb >> 8) & 0xFF) +
	       0.0722 * accent_linear_channel(rgb & 0xFF);
}
static inline double accent_contrast(double a, double b) {
	double hi = a > b ? a : b, lo = a > b ? b : a;
	return (hi + 0.05) / (lo + 0.05);
}
static inline unsigned accent_ink(unsigned rgb) {
	unsigned dark = 0x14100A, light = 0xFFF7EC;
	double bg = accent_luminance(rgb);
	return accent_contrast(bg, accent_luminance(dark)) >= accent_contrast(bg, accent_luminance(light)) ? dark : light;
}
static inline unsigned accent_mix(unsigned rgb, unsigned toward, double amount) {
	if (amount < 0.0) amount = 0.0;
	if (amount > 1.0) amount = 1.0;
	unsigned out = 0;
	for (int shift = 16; shift >= 0; shift -= 8) {
		double a = (double)((rgb >> shift) & 0xFFu);
		double b = (double)((toward >> shift) & 0xFFu);
		unsigned c = (unsigned)lround(a + (b - a) * amount);
		out = (out << 8) | (c & 0xFF);
	}
	return out;
}
/* One full hue wheel every eight seconds, rendered as a saturated RGB
 * triple.  t is seconds since rainbow mode was switched on. */
static inline unsigned rainbow_color(double t) {
	double phase = fmod(t, 8.0);
	if (phase < 0.0) phase += 8.0;
	double h = phase * 0.75;
	int i = (int)h;
	double f = h - i, q = 1.0 - f;
	double r = 0.0, g = 0.0, b = 0.0;
	switch (i) {
	case 0: r = 1.0; g = f;   b = 0.0; break;
	case 1: r = q;   g = 1.0; b = 0.0; break;
	case 2: r = 0.0; g = 1.0; b = f;   break;
	case 3: r = 0.0; g = q;   b = 1.0; break;
	case 4: r = f;   g = 0.0; b = 1.0; break;
	default:r = 1.0; g = 0.0; b = q;   break;
	}
	return ((unsigned)lround(r * 255.0) << 16) |
	       ((unsigned)lround(g * 255.0) << 8) |
	       (unsigned)lround(b * 255.0);
}

/* Apply only the drawing colors; never replace the base accent. */
static inline void accent_apply(unsigned rgb) {
	accent_rgb = rgb;
	accent_hi_rgb = accent_mix(rgb, 0xFFFFFF, 0.16);
	accent_lo_rgb = accent_mix(rgb, 0x000000, 0.14);
	on_accent_rgb = accent_ink(rgb);
}
static inline void accent_set(unsigned rgb) {
	accent_base_rgb = rgb;
	accent_apply(rgb);
}
static inline void rainbow_set(int on, double t) {
	int was_on = rainbow_mode;
	rainbow_mode = on ? 1 : 0;
	if (rainbow_mode) {
		if (!was_on) {
			rainbow_start = t;
			accent_apply(rainbow_color(0.0));
		}
	} else if (was_on) {
		accent_apply(accent_base_rgb);
	}
}
/* Called from each frame callback so both greeter and lock screens cycle.
 * Returns true only when the visible colour actually changed. */
static inline bool accent_tick(double t) {
	if (!rainbow_mode)
		return false;
	unsigned rgb = rainbow_color(t - rainbow_start);
	if (rgb == accent_rgb)
		return false;
	accent_apply(rgb);
	return true;
}
#define ACCENT_CONF_PATH "/etc/jt/accent.conf"
#define RAINBOW_CONF_PATH "/etc/jt/rainbow.conf"
#define FONTS_CONF_PATH "/etc/jt/fonts.conf"

/* Read the shared interface font. Accepts "font=", "font_family=" or a bare
 * family name; the install default is already in jt_font_family. */
static inline void fonts_load_default(void) {
	FILE *f = fopen(FONTS_CONF_PATH, "r");
	if (!f) return;
	char line[256];
	while (fgets(line, sizeof(line), f)) {
		char *s = line;
		while (*s == ' ' || *s == '\t') s++;
		char *e = s + strlen(s);
		while (e > s && (e[-1] == ' ' || e[-1] == '\t' ||
		                 e[-1] == '\n' || e[-1] == '\r')) *--e = '\0';
		if (!*s || *s == '#') continue;
		char *eq = strchr(s, '=');
		char *key = "";
		char *value = s;
		if (eq) {
			*eq = '\0';
			key = s;
			value = eq + 1;
			char *ke = key + strlen(key);
			while (ke > key && (ke[-1] == ' ' || ke[-1] == '\t')) *--ke = '\0';
			while (*value == ' ' || *value == '\t') value++;
		}
		if (!*value) continue;
		if (!*key || !strcasecmp(key, "font") ||
		    !strcasecmp(key, "font_family")) {
			snprintf(jt_font_family, sizeof(jt_font_family), "%s", value);
			break;
		}
	}
	fclose(f);
}

static inline void accent_load_default(void) {
	FILE *f = fopen(ACCENT_CONF_PATH, "r");
	if (!f) return;
	char buf[64];
	if (fgets(buf, sizeof(buf), f)) {
		char *s = buf;
		while (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r') s++;
		char *e = s + strlen(s);
		while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\n' || e[-1] == '\r')) *--e = '\0';
		unsigned rgb;
		if (accent_parse(s, &rgb)) accent_set(rgb);
	}
	fclose(f);
}

static inline void accent_cli(int *argc, char **argv, int lock_mode) {
	accent_load_default();
	int config_rainbow = rainbow_load_default();
	int cli_rainbow = 0;
	for (int i = 1; i < *argc; i++) {
		if (!strcmp(argv[i], "--rainbow") || !strcmp(argv[i], "rainbow")) {
			cli_rainbow = 1;
			for (int j = i; j + 1 < *argc; j++) argv[j] = argv[j+1];
			(*argc)--; i--;
			continue;
		}
		const char *val = NULL; int consume = 0;
		if (!strcmp(argv[i], "--accent") && i + 1 < *argc) { val = argv[i+1]; consume = 2; }
		else if (!strncmp(argv[i], "--accent=", 9)) { val = argv[i]+9; consume = 1; }
		else if (argv[i][0] == '#') { val = argv[i]; consume = 1; }
		if (!val) continue;
		unsigned rgb;
		if (accent_parse(val, &rgb)) {
			rainbow_set(0, ui_mono_sec()); /* an explicit color takes over */
			accent_set(rgb);
			for (int j = i; j + consume < *argc; j++) argv[j] = argv[j+consume];
			*argc -= consume; i--;
		}
	}
	/* A JTLab-launched locker gets an accent argument for its base color, but
	 * that automatic argument must not override the shared rainbow switch.
	 * An explicit rainbow flag also wins regardless of argument order. */
	if (cli_rainbow || (lock_mode && config_rainbow))
		rainbow_set(1, ui_mono_sec());
	/* Start polling from the state we just applied; otherwise the first poll
	 * would see the config as "changed" and undo an explicit CLI accent. */
	rainbow_conf_snapshot();
}

static inline void ui_init(struct ui_state *ui, const char *preset_user) {
	memset(ui, 0, sizeof(*ui));
	fonts_load_default();
	ui->focus = (preset_user && preset_user[0]) ? FIELD_PASS : FIELD_USER;
	if (preset_user) snprintf(ui->username, sizeof(ui->username), "%s", preset_user);
	ui->t0 = ui_mono_sec();
}

static inline void paint_dust(cairo_t *cr, double t, double w, double h, bool active) {
	const double DW = 540.0, DH = 640.0;
	double sx = w / DW, sy = h / DH;
	const double x_margin = 34.0, x_span = DW - 2.0 * x_margin;
	const double y_span = 328.0, y_bottom = 332.0;
	for (int i = 0; i < 26; i++) {
		double seed = (double)(i + 1) * 12.9898;
		double base_x = (x_margin + fmod(seed * 37.719, x_span)) * sx;
		double speed = 5.0 + fmod(seed * 11.13, 13.0);
		double ph = fmod((seed * 19.19 + t * speed * (active ? 1.55 : 1.0)) / y_span, 1.0);
		if (ph < 0.0) ph += 1.0;
		double y = (y_bottom - ph * y_span) * sy;
		double x = base_x + sin(t * 0.33 + i * 1.7) * (5.0 + fmod(seed * 3.3, 7.0)) * sx;
		double a = (0.035 + 0.075 * (0.5 + 0.5 * sin(t * 0.5 + i * 2.1))) * (active ? 1.55 : 1.0);
		double rad = 0.7 + fmod(seed * 5.7, 1.25);
		unsigned col = C_FG;
		if (i % 7 == 2) col = C_ACCENT;
		else if (i % 11 == 5) col = C_GREEN;
		ui_rgba(cr, col, a);
		cairo_arc(cr, x, y, rad, 0.0, 2.0 * PI);
		cairo_fill(cr);
	}
}

#define AMBIENT_RADIUS 232.0
#define AMBIENT_INNER_RADIUS 18.0

/* The glow's alpha profile is fixed; only its overall opacity changes with
 * time. Rasterizing the radial gradient once and reusing it as an A8 mask
 * avoids re-evaluating the gradient for every pixel on every frame. */
static cairo_surface_t *ambient_mask_get(void) {
	static cairo_surface_t *mask;
	if (mask) return mask;
	int d = (int)(AMBIENT_RADIUS * 2.0);
	mask = cairo_image_surface_create(CAIRO_FORMAT_A8, d, d);
	if (cairo_surface_status(mask) != CAIRO_STATUS_SUCCESS) {
		cairo_surface_destroy(mask);
		mask = NULL;
		return NULL;
	}
	cairo_t *m = cairo_create(mask);
	cairo_pattern_t *p = cairo_pattern_create_radial(d / 2.0, d / 2.0,
		AMBIENT_INNER_RADIUS, d / 2.0, d / 2.0, AMBIENT_RADIUS);
	cairo_pattern_add_color_stop_rgba(p, 0.0, 0, 0, 0, 1.0);
	cairo_pattern_add_color_stop_rgba(p, 0.55, 0, 0, 0, 0.28);
	cairo_pattern_add_color_stop_rgba(p, 1.0, 0, 0, 0, 0.0);
	cairo_set_source(m, p);
	cairo_paint(m);
	cairo_pattern_destroy(p);
	cairo_destroy(m);
	return mask;
}

static inline void paint_ambient(cairo_t *cr, double t, double cx, double cy, bool active) {
	double breath = 0.5 + 0.5 * sin(t * 0.55);
	double glow = (active ? 0.080 : 0.042) * (0.72 + 0.28 * breath);
	cairo_surface_t *mask = ambient_mask_get();
	if (!mask) return;
	cairo_save(cr);
	cairo_set_source_rgba(cr, R_(C_ACCENT), G_(C_ACCENT), B_(C_ACCENT), glow);
	cairo_mask_surface(cr, mask, cx - AMBIENT_RADIUS, cy - AMBIENT_RADIUS);
	cairo_restore(cr);
}

static inline void ui_draw(cairo_t *cr, struct ui_state *ui, int w, int h) {
	double t = ui_mono_sec() - ui->t0;
	ui_rgba(cr, C_BG, 1.0);
	cairo_paint(cr);

	double cx = w / 2.0, cy = h / 2.0 - 40.0;
	paint_ambient(cr, t, cx, cy, ui->authenticating);
	paint_dust(cr, t, w, h, ui->authenticating);

	double card_w = 420.0, card_h = 320.0;
	double card_x = (w - card_w) / 2.0, card_y = (h - card_h) / 2.0 - 10.0;
	ui_rgba(cr, 0x0F1011, 0.92);
	ui_rounded_rect(cr, card_x, card_y, card_w, card_h, 14.0);
	cairo_fill(cr);
	ui_rgba(cr, C_BORDER, 0.45);
	cairo_set_line_width(cr, 1.0);
	ui_rounded_rect(cr, card_x + 0.5, card_y + 0.5, card_w - 1.0, card_h - 1.0, 13.5);
	cairo_stroke(cr);

	const char *session_name = (ui->session_count > 0)
		? ui->sessions[ui->session_index].name : "jtlabwc";
	char subtitle[160];
	snprintf(subtitle, sizeof(subtitle), "Sign in to start %s", session_name);
	ui_text(cr, "Hi", 22.0, 700, C_FG, 0.96, cx, card_y + 34.0, ALIGN_CENTER);
	ui_text(cr, subtitle, 11.5, 400, C_DIM, 0.9, cx, card_y + 64.0, ALIGN_CENTER);

	double fx = card_x + 36.0, fw = card_w - 72.0, fh = 44.0;
	if (ui->session_menu && ui->session_count > 0) {
		ui_text(cr, "Select session", 12.0, 600, C_FG, 0.95, cx, card_y + 104.0, ALIGN_CENTER);
		int visible = 6;
		int first = ui->session_index >= visible ? ui->session_index - visible + 1 : 0;
		int last = first + visible;
		if (last > ui->session_count) last = ui->session_count;
		for (int i = first; i < last; i++) {
			double ry = card_y + 132.0 + (double)(i - first) * 24.0;
			bool sel = (i == ui->session_index);
			if (sel) {
				ui_rgba(cr, C_ACCENT, 0.20);
				ui_rounded_rect(cr, fx, ry - 4.0, fw, 22.0, 6.0);
				cairo_fill(cr);
			}
			ui_text(cr, ui->sessions[i].name, 12.0, sel ? 600 : 400,
				sel ? C_ACCENT_HI : C_FG, sel ? 1.0 : 0.85,
				fx + 12.0, ry - 1.0, ALIGN_LEFT);
		}
		ui_text(cr, "Ctrl+Tab / Up/Down: choose   Enter: confirm   Esc: close",
			9.0, 400, C_FAINT, 0.7, cx, card_y + 286.0, ALIGN_CENTER);
	} else {
		double uy = card_y + 104.0, py = card_y + 164.0;
		for (int i = 0; i < 2; i++) {
			double y = i == 0 ? uy : py;
			bool focused = ui->focus == i;
			ui_rgba(cr, 0x0A0A0C, 0.95);
			ui_rounded_rect(cr, fx, y, fw, fh, 8.0);
			cairo_fill(cr);
			ui_rgba(cr, focused ? C_ACCENT : C_BORDER, focused ? 0.85 : 0.45);
			cairo_set_line_width(cr, focused ? 1.4 : 1.0);
			ui_rounded_rect(cr, fx + 0.5, y + 0.5, fw - 1.0, fh - 1.0, 7.5);
			cairo_stroke(cr);
			const char *label = i == 0 ? "Username" : "Password";
			const char *val = i == 0 ? ui->username : ui->password;
			char display[160] = {0};
			if (i == 1) {
				size_t n = strlen(val); if (n > 40) n = 40;
				for (size_t k = 0; k < n; k++) display[k] = '*';
				display[n] = '\0';
			} else {
				snprintf(display, sizeof(display), "%s", val);
			}
			if (display[0]) ui_text(cr, display, 13.0, 400, C_FG, 0.95, fx + 14.0, y + 13.0, ALIGN_LEFT);
			else ui_text(cr, label, 12.0, 400, C_FAINT, 0.8, fx + 14.0, y + 14.0, ALIGN_LEFT);
			if (focused) {
				double caret_x = fx + 14.0 + (double)strlen(display) * (i==1?8.0:7.5);
				double blink = 0.35 + 0.65 * (0.5 + 0.5 * sin(t * 5.0));
				ui_rgba(cr, C_ACCENT, blink);
				cairo_rectangle(cr, caret_x, y + 11.0, 1.5, 22.0);
				cairo_fill(cr);
			}
		}

		double bw = 160.0, bh = 42.0, bx = cx - bw / 2.0, by = card_y + 230.0;
		ui_rgba(cr, ui->authenticating ? C_ACCENT_LO : C_ACCENT, 1.0);
		ui_rounded_rect(cr, bx, by, bw, bh, 21.0);
		cairo_fill(cr);
		ui_text(cr, ui->authenticating ? "Signing in..." : "Sign in", 13.5, 600, C_ON_ACCENT, 1.0, cx, by + 12.0, ALIGN_CENTER);
		if (ui->msg_set) ui_text(cr, ui->message, 11.0, 500, ui->msg_color, 0.95, cx, card_y + 286.0, ALIGN_CENTER);
		if (ui->session_count > 0) {
			char session_line[192];
			snprintf(session_line, sizeof(session_line), "Session: %s   (Ctrl+Tab to change)", session_name);
			ui_text(cr, session_line, 9.5, 500, C_ACCENT_HI, 0.85, cx, h - 46.0, ALIGN_CENTER);
		}
		ui_text(cr, "Enter: sign in   Tab: next field   Esc: clear", 9.5, 400, C_FAINT, 0.7,
			cx, h - (ui->session_count > 0 ? 26.0 : 28.0), ALIGN_CENTER);
	}
}

struct pam_conv_ctx { const char *password; };
static inline int pam_conv_cb(int num_msg, const struct pam_message **msg,
		struct pam_response **resp, void *appdata_ptr) {
	struct pam_conv_ctx *ctx = appdata_ptr;
	if (num_msg <= 0) return PAM_CONV_ERR;
	struct pam_response *replies = calloc(num_msg, sizeof(struct pam_response));
	if (!replies) return PAM_CONV_ERR;
	for (int i = 0; i < num_msg; i++) {
		if (msg[i]->msg_style == PAM_PROMPT_ECHO_OFF || msg[i]->msg_style == PAM_PROMPT_ECHO_ON)
			replies[i].resp = strdup(ctx && ctx->password ? ctx->password : "");
	}
	*resp = replies; return PAM_SUCCESS;
}

/* Authenticate only (used by --lock to verify password). Does not open a login session. */
static inline bool ui_pam_auth(const char *user, const char *pass, char *err, size_t errlen) {
	struct pam_conv_ctx ctx = { .password = pass };
	struct pam_conv conv = { .conv = pam_conv_cb, .appdata_ptr = &ctx };
	pam_handle_t *pamh = NULL;
	int r = pam_start("jtgreeter", user, &conv, &pamh);
	if (r != PAM_SUCCESS) {
		if (err && errlen) snprintf(err, errlen, "PAM start failed");
		return false;
	}
	r = pam_authenticate(pamh, 0);
	if (r == PAM_SUCCESS) r = pam_acct_mgmt(pamh, 0);
	if (r == PAM_SUCCESS) {
		pam_setcred(pamh, PAM_ESTABLISH_CRED);
		pam_setcred(pamh, PAM_DELETE_CRED);
		pam_end(pamh, r);
		return true;
	}
	if (err && errlen) snprintf(err, errlen, "%s", pam_strerror(pamh, r));
	pam_end(pamh, r);
	return false;
}

/* Persistent conversation context for greeter login: pamh may be used after
 * ui_pam_authenticate_user() returns (open session, getenvlist, close), so the
 * conv pointer/appdata must remain valid for the lifetime of the handle. */
static struct pam_conv_ctx g_pam_login_ctx;
static char g_pam_login_password[128];
static struct pam_conv g_pam_login_conv = { .conv = pam_conv_cb, .appdata_ptr = &g_pam_login_ctx };

static inline void ui_pam_login_clear_password(void) {
	memset(g_pam_login_password, 0, sizeof(g_pam_login_password));
	g_pam_login_ctx.password = NULL;
}

/* Greeter login step 1: verify credentials while greeter UI/compositor is running.
 * On success returns an open pam handle; call ui_pam_open_session() later (after
 * greeter releases seat/DRM) then ui_pam_login_end() after session exits. */
static inline bool ui_pam_authenticate_user(const char *user, const char *pass,
		pam_handle_t **out_pamh, char *err, size_t errlen) {
	*out_pamh = NULL;
	snprintf(g_pam_login_password, sizeof(g_pam_login_password), "%s", pass ? pass : "");
	g_pam_login_ctx.password = g_pam_login_password;
	pam_handle_t *pamh = NULL;
	int r = pam_start("jtgreeter", user, &g_pam_login_conv, &pamh);
	if (r != PAM_SUCCESS) {
		ui_pam_login_clear_password();
		if (err && errlen) snprintf(err, errlen, "PAM start failed");
		return false;
	}
	pam_set_item(pamh, PAM_TTY, "/dev/tty1");
	r = pam_authenticate(pamh, 0);
	if (r != PAM_SUCCESS) goto fail;
	r = pam_acct_mgmt(pamh, 0);
	if (r == PAM_NEW_AUTHTOK_REQD) {
		/* The conversation callback only has the password the user just typed;
		 * using it for the "new password" prompts would keep the expired one. */
		if (err && errlen)
			snprintf(err, errlen, "Password expired; contact an administrator");
		pam_end(pamh, r);
		ui_pam_login_clear_password();
		return false;
	}
	if (r != PAM_SUCCESS) goto fail;
	/* Password no longer needed after successful auth; keep conv struct valid. */
	ui_pam_login_clear_password();
	*out_pamh = pamh;
	return true;
fail:
	if (err && errlen) snprintf(err, errlen, "%s", pam_strerror(pamh, r));
	pam_end(pamh, r);
	ui_pam_login_clear_password();
	return false;
}

/* Greeter login step 2: establish creds and open PAM session (run after greeter
 * compositor/seat is released, before launching the user session). */
static inline bool ui_pam_open_session(pam_handle_t *pamh, char *err, size_t errlen) {
	if (!pamh) return false;

	/* Help pam_systemd/logind register a proper graphical user session on tty1. */
	pam_putenv(pamh, "XDG_SEAT=seat0");
	pam_putenv(pamh, "XDG_VTNR=1");
	pam_putenv(pamh, "XDG_SESSION_TYPE=wayland");
	pam_putenv(pamh, "XDG_SESSION_CLASS=user");

	int r = pam_setcred(pamh, PAM_ESTABLISH_CRED);
	if (r != PAM_SUCCESS) goto fail;
	r = pam_open_session(pamh, 0);
	if (r != PAM_SUCCESS) {
		pam_setcred(pamh, PAM_DELETE_CRED);
		goto fail;
	}
	return true;
fail:
	if (err && errlen) snprintf(err, errlen, "%s", pam_strerror(pamh, r));
	pam_end(pamh, r);
	ui_pam_login_clear_password();
	return false;
}

static inline void ui_pam_login_end(pam_handle_t *pamh) {
	if (!pamh) return;
	pam_close_session(pamh, 0);
	pam_setcred(pamh, PAM_DELETE_CRED);
	pam_end(pamh, PAM_SUCCESS);
	ui_pam_login_clear_password();
}


#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glib.h>
#include <grp.h>
#include <limits.h>
#include <paths.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

int run_lock_mode(int argc, char **argv);

struct server;
struct g_output {
	struct wl_list link;
	struct server *server;
	struct wlr_output *wlr_output;
	struct wl_listener frame;
	struct wl_listener destroy;
	struct wl_listener request_state;
	/* Reused between frames: allocating a full-screen buffer and texture on
	 * every frame churns tens of MB and fragments the heap. */
	unsigned char *pixels;
	size_t pixels_size;
	struct wlr_texture *texture;
	int texture_w, texture_h;
};

struct g_keyboard {
	struct wl_list link;
	struct server *server;
	struct wlr_keyboard *wlr_keyboard;
	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};

struct server {
	struct wl_display *wl_display;
	struct wlr_backend *backend;
	struct wlr_session *session;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_output_layout *output_layout;
	struct wl_list outputs;
	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;

	struct wlr_seat *seat;
	struct wl_list keyboards;
	struct wl_listener new_input;
	struct wl_listener request_set_selection;

	struct xkb_context *xkb_ctx;

	struct ui_state ui;
	bool running;
	bool launch_jtlabwc;
	pam_handle_t *pamh;
	struct wl_event_source *rainbow_timer;
};

#define SESSION_STATE_DIR "/var/lib/jtgreeter"
#define SESSION_STATE_FILE SESSION_STATE_DIR "/session"

static int session_name_cmp(const void *a, const void *b) {
	const struct ui_session *sa = a;
	const struct ui_session *sb = b;
	return strcmp(sa->name, sb->name);
}

/* Strip .desktop field codes (%f, %u, %i, ...) from an Exec line. */
static void strip_desktop_field_codes(char *s) {
	char *r = s, *w = s;
	while (*r) {
		if (*r == '%') {
			r++;
			if (*r == '%') {
				*w++ = '%';
				r++;
			} else if (*r) {
				r++;
			} else {
				break;
			}
		} else {
			*w++ = *r++;
		}
	}
	*w = '\0';
}

static bool parse_session_desktop(const char *path, const char *basename,
		struct ui_session *out) {
	FILE *f = fopen(path, "r");
	if (!f) return false;
	char line[512];
	bool hidden = false;
	char name[sizeof(out->name)] = {0};
	char desktopnames[sizeof(out->desktop)] = {0};
	char exec[sizeof(out->exec)] = {0};
	while (fgets(line, sizeof(line), f)) {
		char *nl = strpbrk(line, "\r\n");
		if (nl) *nl = '\0';
		if (line[0] == '#' || line[0] == '[') continue;
		if (!strncmp(line, "Name=", 5) && !name[0])
			snprintf(name, sizeof(name), "%s", line + 5);
		else if (!strncmp(line, "DesktopNames=", 13) && !desktopnames[0])
			snprintf(desktopnames, sizeof(desktopnames), "%s", line + 13);
		else if (!strncmp(line, "Exec=", 5) && !exec[0])
			snprintf(exec, sizeof(exec), "%s", line + 5);
		else if (!strncmp(line, "Hidden=", 7) && !strcmp(line + 7, "true"))
			hidden = true;
		else if (!strncmp(line, "NoDisplay=", 10) && !strcmp(line + 10, "true"))
			hidden = true;
	}
	fclose(f);
	if (hidden || !name[0] || !exec[0]) return false;
	strip_desktop_field_codes(exec);
	if (!exec[0]) return false;
	snprintf(out->key, sizeof(out->key), "%s", basename);
	if (desktopnames[0]) {
		char *sep = strchr(desktopnames, ';');
		if (sep) *sep = '\0';
		snprintf(out->desktop, sizeof(out->desktop), "%s", desktopnames);
	} else {
		snprintf(out->desktop, sizeof(out->desktop), "%s", basename);
	}
	snprintf(out->name, sizeof(out->name), "%s", name);
	snprintf(out->exec, sizeof(out->exec), "%s", exec);
	return true;
}

static void discover_sessions(struct ui_state *ui) {
	ui->session_count = 0;
	const char *dirs[] = {
		"/usr/local/share/wayland-sessions",
		"/usr/share/wayland-sessions",
		NULL
	};
	for (int d = 0; dirs[d] && ui->session_count < UI_MAX_SESSIONS; d++) {
		DIR *dir = opendir(dirs[d]);
		if (!dir) continue;
		struct dirent *ent;
		while ((ent = readdir(dir)) != NULL && ui->session_count < UI_MAX_SESSIONS) {
			if (ent->d_name[0] == '.') continue;
			size_t len = strlen(ent->d_name);
			if (len <= 8 || strcmp(ent->d_name + len - 8, ".desktop") != 0)
				continue;
			char path[PATH_MAX];
			int pn = snprintf(path, sizeof(path), "%s/%s", dirs[d], ent->d_name);
			if (pn < 0 || (size_t)pn >= sizeof(path)) continue;
			char key[sizeof(ui->sessions[0].key)];
			snprintf(key, sizeof(key), "%.*s", (int)(len - 8), ent->d_name);
			struct ui_session tmp;
			memset(&tmp, 0, sizeof(tmp));
			if (!parse_session_desktop(path, key, &tmp))
				continue;
			bool dup = false;
			for (int i = 0; i < ui->session_count; i++) {
				if (!strcmp(ui->sessions[i].name, tmp.name) ||
				    !strcmp(ui->sessions[i].key, tmp.key)) {
					dup = true;
					break;
				}
			}
			if (dup) continue;
			ui->sessions[ui->session_count++] = tmp;
		}
		closedir(dir);
	}
	if (ui->session_count == 0) {
		snprintf(ui->sessions[0].key, sizeof(ui->sessions[0].key), "jtlabwc");
		snprintf(ui->sessions[0].desktop, sizeof(ui->sessions[0].desktop), "jtlabwc");
		snprintf(ui->sessions[0].name, sizeof(ui->sessions[0].name), "jtlabwc");
		snprintf(ui->sessions[0].exec, sizeof(ui->sessions[0].exec), "jtlabwc");
		ui->session_count = 1;
	}
	qsort(ui->sessions, (size_t)ui->session_count, sizeof(ui->sessions[0]), session_name_cmp);
	ui->session_index = 0;
}

static void session_state_load(struct ui_state *ui) {
	char saved[sizeof(ui->sessions[0].key)] = {0};
	int fd = open(SESSION_STATE_FILE, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return;
	ssize_t n = read(fd, saved, sizeof(saved) - 1);
	close(fd);
	if (n <= 0) return;
	saved[n] = '\0';
	char *nl = strpbrk(saved, "\r\n");
	if (nl) *nl = '\0';
	if (!saved[0]) return;
	for (int i = 0; i < ui->session_count; i++) {
		if (!strcmp(ui->sessions[i].key, saved)) {
			ui->session_index = i;
			return;
		}
	}
}

static void session_state_save(struct ui_state *ui) {
	if (ui->session_count <= 0) return;
	if (mkdir(SESSION_STATE_DIR, 0755) < 0 && errno != EEXIST) return;
	int fd = open(SESSION_STATE_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
	if (fd < 0) return;
	const char *key = ui->sessions[ui->session_index].key;
	(void)write(fd, key, strlen(key));
	(void)write(fd, "\n", 1);
	close(fd);
}

static void launch_session(struct server *srv) {
	srv->launch_jtlabwc = true;
	srv->running = false;
	if (srv->wl_display) {
		wl_display_terminate(srv->wl_display);
	}
}

static void greeter_try_login(struct server *srv) {
	if (srv->ui.authenticating || srv->ui.success) return;
	if (!srv->ui.username[0] || !srv->ui.password[0]) {
		snprintf(srv->ui.message, sizeof(srv->ui.message), "Enter username and password");
		srv->ui.msg_color = C_RED; srv->ui.msg_set = true;
		return;
	}
	srv->ui.authenticating = true;
	snprintf(srv->ui.message, sizeof(srv->ui.message), "Authenticating...");
	srv->ui.msg_color = C_DIM; srv->ui.msg_set = true;

	char err[256] = {0};
	pam_handle_t *pamh = NULL;
	/* Authenticate now; open PAM session after greeter releases seat/DRM. */
	bool ok = ui_pam_authenticate_user(srv->ui.username, srv->ui.password, &pamh, err, sizeof(err));
	srv->ui.authenticating = false;
	memset(srv->ui.password, 0, sizeof(srv->ui.password));
	if (ok) {
		srv->pamh = pamh;
		srv->ui.success = true;
		const char *session_name = srv->ui.session_count > 0
			? srv->ui.sessions[srv->ui.session_index].name : "jtlabwc";
		snprintf(srv->ui.message, sizeof(srv->ui.message), "Starting %s...", session_name);
		srv->ui.msg_color = C_GREEN; srv->ui.msg_set = true;
		launch_session(srv);
	} else {
		srv->pamh = NULL;
		snprintf(srv->ui.message, sizeof(srv->ui.message), "%s", err[0] ? err : "Authentication failed");
		srv->ui.msg_color = C_RED; srv->ui.msg_set = true;
	}
}

static void greeter_handle_key(struct server *srv, xkb_keysym_t sym, uint32_t mods) {
	if (srv->ui.success) return;

	/* Ctrl+Tab cycles sessions and opens the session menu. */
	if ((mods & WLR_MODIFIER_CTRL) &&
	    (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab)) {
		if (srv->ui.session_count > 0) {
			int dir = (mods & WLR_MODIFIER_SHIFT) ? -1 : 1;
			srv->ui.session_index = (srv->ui.session_index + dir +
				srv->ui.session_count) % srv->ui.session_count;
			srv->ui.session_menu = true;
			session_state_save(&srv->ui);
		}
		return;
	}

	if (srv->ui.session_menu) {
		if (sym == XKB_KEY_Escape) {
			srv->ui.session_menu = false;
		} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
			srv->ui.session_menu = false;
			session_state_save(&srv->ui);
		} else if (sym == XKB_KEY_Up || sym == XKB_KEY_Down ||
			   sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
			if (srv->ui.session_count > 0) {
				int dir = (sym == XKB_KEY_Up || sym == XKB_KEY_ISO_Left_Tab) ? -1 : 1;
				srv->ui.session_index = (srv->ui.session_index + dir +
					srv->ui.session_count) % srv->ui.session_count;
				session_state_save(&srv->ui);
			}
		}
		return;
	}

	if (sym == XKB_KEY_Escape) {
		if (srv->ui.focus == FIELD_PASS) memset(srv->ui.password, 0, sizeof(srv->ui.password));
		else memset(srv->ui.username, 0, sizeof(srv->ui.username));
		srv->ui.msg_set = false;
	} else if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
		srv->ui.focus = 1 - srv->ui.focus;
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		if (srv->ui.focus == FIELD_USER) srv->ui.focus = FIELD_PASS;
		else greeter_try_login(srv);
	} else if (sym == XKB_KEY_BackSpace) {
		char *buf = srv->ui.focus == FIELD_PASS ? srv->ui.password : srv->ui.username;
		size_t n = strlen(buf);
		/* Characters are inserted as UTF-8; don't leave a dangling lead byte. */
		while (n > 0 && ((unsigned char)buf[n-1] & 0xC0) == 0x80) n--;
		if (n > 0) n--;
		buf[n] = '\0';
	} else {
		char ch[8];
		int n = xkb_keysym_to_utf8(sym, ch, sizeof(ch));
		if (n > 1) {
			char *buf = srv->ui.focus == FIELD_PASS ? srv->ui.password : srv->ui.username;
			size_t cur = strlen(buf);
			size_t cap = (srv->ui.focus == FIELD_PASS) ? sizeof(srv->ui.password) : sizeof(srv->ui.username);
			if (cur + (size_t)(n-1) < cap - 1) {
				memcpy(buf + cur, ch, (size_t)(n-1));
				buf[cur + (size_t)(n-1)] = '\0';
			}
		}
	}
}

static void keyboard_handle_modifiers(struct wl_listener *listener, void *data) {
	(void)data;
	struct g_keyboard *kb = wl_container_of(listener, kb, modifiers);
	wlr_seat_set_keyboard(kb->server->seat, kb->wlr_keyboard);
	wlr_seat_keyboard_notify_modifiers(kb->server->seat, &kb->wlr_keyboard->modifiers);
}

static bool vt_switch_keysym(struct server *srv, xkb_keysym_t sym, uint32_t mods) {
	if (!srv->session) return false;
	if ((mods & (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT)) != (WLR_MODIFIER_CTRL | WLR_MODIFIER_ALT))
		return false;

	unsigned vt = 0;
	if (sym >= XKB_KEY_F1 && sym <= XKB_KEY_F12) {
		vt = (unsigned)(sym - XKB_KEY_F1 + 1);
	} else if (sym >= XKB_KEY_XF86Switch_VT_1 && sym <= XKB_KEY_XF86Switch_VT_12) {
		vt = (unsigned)(sym - XKB_KEY_XF86Switch_VT_1 + 1);
	}
	if (vt == 0) return false;

	wlr_session_change_vt(srv->session, vt);
	return true;
}

static void keyboard_handle_key(struct wl_listener *listener, void *data) {
	struct g_keyboard *kb = wl_container_of(listener, kb, key);
	struct server *srv = kb->server;
	struct wlr_keyboard_key_event *event = data;
	uint32_t keycode = event->keycode + 8;
	const xkb_keysym_t *syms;
	int nsyms = xkb_state_key_get_syms(kb->wlr_keyboard->xkb_state, keycode, &syms);
	uint32_t mods = wlr_keyboard_get_modifiers(kb->wlr_keyboard);
	if (event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		for (int i = 0; i < nsyms; i++) {
			if (vt_switch_keysym(srv, syms[i], mods))
				return;
			greeter_handle_key(srv, syms[i], mods);
		}
	}
}

static void update_seat_capabilities(struct server *srv) {
	uint32_t caps = 0;
	if (!wl_list_empty(&srv->keyboards)) caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	wlr_seat_set_capabilities(srv->seat, caps);
}

static void keyboard_handle_destroy(struct wl_listener *listener, void *data) {
	(void)data;
	struct g_keyboard *kb = wl_container_of(listener, kb, destroy);
	struct server *srv = kb->server;
	wl_list_remove(&kb->modifiers.link);
	wl_list_remove(&kb->key.link);
	wl_list_remove(&kb->destroy.link);
	wl_list_remove(&kb->link);
	free(kb);
	update_seat_capabilities(srv);
}

static void server_new_keyboard(struct server *srv, struct wlr_input_device *device) {
	struct wlr_keyboard *wlr_keyboard = wlr_keyboard_from_input_device(device);
	struct g_keyboard *kb = calloc(1, sizeof(*kb));
	if (!kb) return;
	kb->server = srv;
	kb->wlr_keyboard = wlr_keyboard;

	struct xkb_context *ctx = srv->xkb_ctx;
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(ctx, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
	wlr_keyboard_set_keymap(wlr_keyboard, keymap);
	xkb_keymap_unref(keymap);
	wlr_keyboard_set_repeat_info(wlr_keyboard, 25, 600);

	kb->modifiers.notify = keyboard_handle_modifiers;
	wl_signal_add(&wlr_keyboard->events.modifiers, &kb->modifiers);
	kb->key.notify = keyboard_handle_key;
	wl_signal_add(&wlr_keyboard->events.key, &kb->key);
	kb->destroy.notify = keyboard_handle_destroy;
	wl_signal_add(&device->events.destroy, &kb->destroy);

	wlr_seat_set_keyboard(srv->seat, kb->wlr_keyboard);
	wl_list_insert(&srv->keyboards, &kb->link);
}

static void server_new_input(struct wl_listener *listener, void *data) {
	struct server *srv = wl_container_of(listener, srv, new_input);
	struct wlr_input_device *device = data;
	if (device->type == WLR_INPUT_DEVICE_KEYBOARD) {
		server_new_keyboard(srv, device);
	}
	update_seat_capabilities(srv);
}

static void server_request_set_selection(struct wl_listener *listener, void *data) {
	struct server *srv = wl_container_of(listener, srv, request_set_selection);
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(srv->seat, event->source, event->serial);
}

static void output_frame(struct wl_listener *listener, void *data) {
	(void)data;
	struct g_output *out = wl_container_of(listener, out, frame);
	struct server *srv = out->server;
	/* The rainbow timer schedules the next frame; do not chain frame
	 * callbacks at display refresh rate for a 10 Hz colour clock. */
	accent_tick(ui_mono_sec());
	int w = out->wlr_output->width;
	int h = out->wlr_output->height;
	if (w <= 0 || h <= 0) return;

	int stride = w * 4;
	size_t sz = (size_t)stride * (size_t)h;
	if (out->pixels_size != sz) {
		unsigned char *pixels = realloc(out->pixels, sz);
		if (!pixels) return;
		out->pixels = pixels;
		out->pixels_size = sz;
	}

	cairo_surface_t *cs = cairo_image_surface_create_for_data(out->pixels,
		CAIRO_FORMAT_ARGB32, w, h, stride);
	cairo_t *cr = cairo_create(cs);
	ui_draw(cr, &srv->ui, w, h);
	cairo_destroy(cr);
	cairo_surface_flush(cs);
	cairo_surface_destroy(cs);

	/* Upload into the existing texture instead of creating a new one. */
	if (!out->texture || out->texture_w != w || out->texture_h != h) {
		if (out->texture) wlr_texture_destroy(out->texture);
		out->texture = wlr_texture_from_pixels(srv->renderer,
			DRM_FORMAT_ARGB8888, (uint32_t)stride, (uint32_t)w, (uint32_t)h, out->pixels);
		out->texture_w = w;
		out->texture_h = h;
	} else {
		struct wlr_readonly_data_buffer *buf = readonly_data_buffer_create(
			DRM_FORMAT_ARGB8888, (size_t)stride, (uint32_t)w, (uint32_t)h, out->pixels);
		if (buf) {
			pixman_region32_t damage;
			pixman_region32_init_rect(&damage, 0, 0, (unsigned)w, (unsigned)h);
			if (!wlr_texture_update_from_buffer(out->texture, &buf->base, &damage)) {
				wlr_texture_destroy(out->texture);
				out->texture = wlr_texture_from_pixels(srv->renderer,
					DRM_FORMAT_ARGB8888, (uint32_t)stride, (uint32_t)w, (uint32_t)h,
					out->pixels);
			}
			pixman_region32_fini(&damage);
			(void)readonly_data_buffer_drop(buf);
		}
	}
	if (!out->texture) return;

	struct wlr_output_state state;
	wlr_output_state_init(&state);
	if (!wlr_output_configure_primary_swapchain(out->wlr_output, &state, &out->wlr_output->swapchain)) {
		wlr_output_state_finish(&state);
		return;
	}
	struct wlr_buffer *buffer = wlr_swapchain_acquire(out->wlr_output->swapchain);
	if (!buffer) {
		wlr_output_state_finish(&state);
		return;
	}

	struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(srv->renderer, buffer, NULL);
	bool rendered = false;
	if (pass) {
		struct wlr_render_rect_options bg = {0};
		bg.box = (struct wlr_box){0, 0, w, h};
		bg.color = (struct wlr_render_color){R_(C_BG), G_(C_BG), B_(C_BG), 1.0f};
		wlr_render_pass_add_rect(pass, &bg);
		struct wlr_render_texture_options to = {0};
		to.texture = out->texture;
		to.dst_box = (struct wlr_box){0, 0, w, h};
		wlr_render_pass_add_texture(pass, &to);
		rendered = wlr_render_pass_submit(pass);
	}
	if (!rendered) {
		wlr_buffer_unlock(buffer);
		wlr_output_state_finish(&state);
		return;
	}

	wlr_output_state_set_buffer(&state, buffer);
	wlr_buffer_unlock(buffer);
	wlr_output_commit_state(out->wlr_output, &state);
	wlr_output_state_finish(&state);
}

/* Wake outputs once so a config change (on or off) paints the current accent.
 * Ongoing hue changes are paced by rainbow_timer_cb(). */
static void schedule_rainbow_frames(struct server *srv) {
	struct g_output *out;
	wl_list_for_each(out, &srv->outputs, link)
		if (out->wlr_output) wlr_output_schedule_frame(out->wlr_output);
}

#define RAINBOW_TICK_MS 100

static int rainbow_timer_cb(void *data) {
	struct server *srv = data;
	if (srv && rainbow_mode) {
		schedule_rainbow_frames(srv);
		if (srv->rainbow_timer)
			wl_event_source_timer_update(srv->rainbow_timer,
				RAINBOW_TICK_MS);
	}
	return 0;
}

static void rainbow_timer_start(struct server *srv) {
	if (!srv || !srv->wl_display)
		return;
	if (!srv->rainbow_timer) {
		srv->rainbow_timer = wl_event_loop_add_timer(
			wl_display_get_event_loop(srv->wl_display),
			rainbow_timer_cb, srv);
	}
	if (srv->rainbow_timer)
		wl_event_source_timer_update(srv->rainbow_timer,
			RAINBOW_TICK_MS);
}

static void rainbow_timer_stop(struct server *srv) {
	if (srv && srv->rainbow_timer)
		wl_event_source_timer_update(srv->rainbow_timer, 0);
}

static void output_request_state(struct wl_listener *listener, void *data) {
	struct g_output *out = wl_container_of(listener, out, request_state);
	struct wlr_output_event_request_state *event = data;
	wlr_output_commit_state(out->wlr_output, event->state);
}

static void output_destroy(struct wl_listener *listener, void *data) {
	(void)data;
	struct g_output *out = wl_container_of(listener, out, destroy);
	wl_list_remove(&out->frame.link);
	wl_list_remove(&out->request_state.link);
	wl_list_remove(&out->destroy.link);
	wl_list_remove(&out->link);
	if (out->texture) wlr_texture_destroy(out->texture);
	free(out->pixels);
	free(out);
}

struct server_g {
	struct server srv;
	struct wl_listener new_output;
};

static void new_output_notify(struct wl_listener *listener, void *data) {
	struct server_g *sg = wl_container_of(listener, sg, new_output);
	struct server *srv = &sg->srv;
	struct wlr_output *wlr_output = data;

	wlr_output_init_render(wlr_output, srv->allocator, srv->renderer);

	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	struct wlr_output_mode *mode = wlr_output_preferred_mode(wlr_output);
	if (mode) wlr_output_state_set_mode(&state, mode);
	wlr_output_commit_state(wlr_output, &state);
	wlr_output_state_finish(&state);

	struct g_output *out = calloc(1, sizeof(*out));
	if (!out) return;
	out->wlr_output = wlr_output;
	out->server = srv;
	out->frame.notify = output_frame;
	wl_signal_add(&wlr_output->events.frame, &out->frame);
	out->request_state.notify = output_request_state;
	wl_signal_add(&wlr_output->events.request_state, &out->request_state);
	out->destroy.notify = output_destroy;
	wl_signal_add(&wlr_output->events.destroy, &out->destroy);
	wl_list_insert(&srv->outputs, &out->link);

	struct wlr_output_layout_output *lout = wlr_output_layout_add_auto(srv->output_layout, wlr_output);
	if (!lout) return;
	struct wlr_scene_output *scene_output = wlr_scene_output_create(srv->scene, wlr_output);
	if (!scene_output) return;
	wlr_scene_output_layout_add_output(srv->scene_layout, lout, scene_output);
}

static void apply_pam_envlist(char **envlist) {
	if (!envlist) return;
	for (char **e = envlist; *e; e++) {
		char *eq = strchr(*e, '=');
		if (eq) {
			*eq = '\0';
			setenv(*e, eq + 1, 1);
			*eq = '=';
		}
	}
}

static void exec_session_as_user(const char *username, char **pam_envlist,
		const char *session_key, const char *session_desktop,
		const char *session_exec) {
	struct passwd *pw = getpwnam(username);
	if (!pw) {
		fprintf(stderr, "jtgreeter: unknown user '%s'\n", username);
		_exit(127);
	}

	if (initgroups(pw->pw_name, pw->pw_gid) < 0) {
		perror("jtgreeter: initgroups");
		_exit(127);
	}
	if (setgid(pw->pw_gid) < 0) {
		perror("jtgreeter: setgid");
		_exit(127);
	}
	if (setuid(pw->pw_uid) < 0) {
		perror("jtgreeter: setuid");
		_exit(127);
	}

	const char *home = pw->pw_dir ? pw->pw_dir : "/";
	const char *shell = (pw->pw_shell && pw->pw_shell[0]) ? pw->pw_shell : "/bin/sh";
	if (chdir(home) < 0) {
		chdir("/");
		home = "/";
	}

	const char *desktop = (session_key && session_key[0]) ? session_key : "jtlabwc";
	const char *current_desktop = (session_desktop && session_desktop[0])
		? session_desktop : desktop;

	/* Base environment similar to what a display manager provides. */
	setenv("HOME", home, 1);
	setenv("USER", pw->pw_name, 1);
	setenv("LOGNAME", pw->pw_name, 1);
	setenv("SHELL", shell, 1);
	setenv("PWD", home, 1);
	if (!getenv("PATH")) {
#ifdef _PATH_DEFPATH
		setenv("PATH", _PATH_DEFPATH, 1);
#else
		setenv("PATH", "/usr/local/bin:/usr/bin:/bin", 1);
#endif
	}
	setenv("XDG_SESSION_TYPE", "wayland", 1);
	setenv("XDG_SESSION_CLASS", "user", 1);
	setenv("XDG_SESSION_DESKTOP", desktop, 1);
	setenv("XDG_CURRENT_DESKTOP", current_desktop, 1);
	setenv("DESKTOP_SESSION", desktop, 1);
	if (!getenv("XDG_SEAT")) setenv("XDG_SEAT", "seat0", 1);
	if (!getenv("XDG_VTNR")) {
		const char *t = ttyname(STDIN_FILENO);
		if (!t) t = ttyname(STDOUT_FILENO);
		if (t && strncmp(t, "/dev/tty", 8) == 0 && t[8] >= '1' && t[8] <= '9')
			setenv("XDG_VTNR", t + 8, 1);
	}

	/* Remove greeter-internal Wayland socket; the selected session starts its own compositor. */
	unsetenv("WAYLAND_DISPLAY");
	unsetenv("DISPLAY");

	/* Apply PAM environment last so pam_elogind/pam_systemd provided vars
	 * (XDG_RUNTIME_DIR, XDG_SESSION_ID, DBUS_SESSION_BUS_ADDRESS, etc.) take effect. */
	apply_pam_envlist(pam_envlist);

	/* Never keep greeter/root runtime dir in the user session. */
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	char user_xdg[128];
	snprintf(user_xdg, sizeof(user_xdg), "/run/user/%d", (int)pw->pw_uid);
	if (!xdg || !xdg[0] || strcmp(xdg, "/run/user/0") == 0) {
		setenv("XDG_RUNTIME_DIR", user_xdg, 1);
		xdg = getenv("XDG_RUNTIME_DIR");
	}

	/* Capture user session output for diagnostics (service runs without a useful stderr). */
	char logpath[512];
	int lfd = -1;
	if (xdg && xdg[0]) {
		snprintf(logpath, sizeof(logpath), "%s/jtgreeter-session.log", xdg);
		lfd = open(logpath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
	}
	if (lfd < 0) {
		snprintf(logpath, sizeof(logpath), "/tmp/jtgreeter-session-%d.log", (int)getuid());
		lfd = open(logpath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
	}
	if (lfd >= 0) {
		(void)dup2(lfd, STDOUT_FILENO);
		(void)dup2(lfd, STDERR_FILENO);
		if (lfd > STDERR_FILENO) close(lfd);
		fprintf(stderr, "\n--- jtgreeter launching %s for user %s (log: %s) ---\n",
			desktop, pw->pw_name, logpath);
		fprintf(stderr, "HOME=%s XDG_RUNTIME_DIR=%s XDG_SESSION_TYPE=%s WAYLAND_DISPLAY=%s DISPLAY=%s PATH=%s\n",
			getenv("HOME") ? getenv("HOME") : "",
			getenv("XDG_RUNTIME_DIR") ? getenv("XDG_RUNTIME_DIR") : "",
			getenv("XDG_SESSION_TYPE") ? getenv("XDG_SESSION_TYPE") : "",
			getenv("WAYLAND_DISPLAY") ? getenv("WAYLAND_DISPLAY") : "",
			getenv("DISPLAY") ? getenv("DISPLAY") : "",
			getenv("PATH") ? getenv("PATH") : "");
	}

	/* Launch the chosen session inside its own D-Bus session. */
	const char *exec_line = (session_exec && session_exec[0]) ? session_exec : "jtlabwc";
	char *exec_copy = strdup(exec_line);
	if (exec_copy) {
		gchar **argv = NULL;
		GError *gerr = NULL;
		if (g_shell_parse_argv(exec_copy, NULL, &argv, &gerr)) {
			int n = 0;
			while (argv && argv[n]) n++;
			bool has_dbus_run = false;
			for (int i = 0; i < n; i++) {
				const char *base = strrchr(argv[i], '/');
				base = base ? base + 1 : argv[i];
				if (!strcmp(base, "dbus-run-session")) {
					has_dbus_run = true;
					break;
				}
			}
			if (has_dbus_run) {
				/* Some session files already wrap themselves. */
				execvp(argv[0], argv);
			} else {
				char **args = calloc((size_t)n + 3, sizeof(char *));
				if (args) {
					int k = 0;
					args[k++] = "dbus-run-session";
					args[k++] = "--";
					for (int i = 0; i < n; i++) args[k++] = argv[i];
					args[k] = NULL;
					execvp("dbus-run-session", args);
					free(args);
				}
			}
			if (argv) g_strfreev(argv);
		}
		if (gerr) g_error_free(gerr);
		free(exec_copy);
	}

	/* Fallback for a broken Exec line. */
	execlp("dbus-run-session", "dbus-run-session", "--", "jtlabwc", (char *)NULL);
	execlp("dbus-run-session", "dbus-run-session", "--", "/usr/local/bin/jtlabwc", (char *)NULL);
	execlp("dbus-run-session", "dbus-run-session", "--", "/usr/bin/jtlabwc", (char *)NULL);
	perror("jtgreeter: failed to exec dbus-run-session");
	_exit(127);
}

static void ensure_greeter_runtime_dir(void) {
	const char *xdg = getenv("XDG_RUNTIME_DIR");
	if (xdg && xdg[0] == '/') {
		struct stat st;
		if (stat(xdg, &st) == 0 && S_ISDIR(st.st_mode))
			return;
	}
	/* Greeter runs as root in minimal init environments; Wayland needs a runtime dir for sockets. */
	const char *dir = "/run/jtgreeter";
	if (getuid() == 0) {
		mkdir("/run/user", 0755);
		mkdir("/run/user/0", 0700);
		chown("/run/user/0", 0, 0);
		dir = "/run/user/0";
	} else {
		mkdir("/run/jtgreeter", 0700);
	}
	setenv("XDG_RUNTIME_DIR", dir, 1);
}

static void clear_tty1_console(void) {
	int fd = open("/dev/tty1", O_WRONLY | O_NOCTTY | O_CLOEXEC);
	if (fd < 0) return;
	const char *seq = "\033[H\033[2J\033[3J";
	(void)write(fd, seq, 11);
	(void)write(fd, "\033[?25h", 6); /* show cursor */
	close(fd);
}

/* Check PATH for an executable without forking a shell first. */
static bool have_cmd(const char *name) {
	const char *path = getenv("PATH");
	if (!path) path = "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
	char buf[PATH_MAX];
	const char *p = path;
	while (*p) {
		const char *end = strchr(p, ':');
		size_t len = end ? (size_t)(end - p) : strlen(p);
		if (len > 0 && len + strlen(name) + 2 < sizeof(buf)) {
			snprintf(buf, sizeof(buf), "%.*s/%s", (int)len, p, name);
			if (access(buf, X_OK) == 0) return true;
		}
		if (!end) break;
		p = end + 1;
	}
	return false;
}

static void stop_tty1_getty_runtime(void) {
	/* Best-effort runtime stop/cleanup for tty1 handoff (OpenRC and systemd).
	 * Avoid killing all tty1 processes here: this can run inside the greeter
	 * during session handoff and terminate jtgreeter itself. Only invoke
	 * tools that actually exist, so a minimal system doesn't fork a shell
	 * per missing command on every login. */
	if (have_cmd("rc-service")) {
		const char *cmds[] = {
			"rc-service agetty.tty1 --ifstarted stop >/dev/null 2>&1",
			"rc-service getty.tty1 --ifstarted stop >/dev/null 2>&1",
			"rc-service agetty-autologin.tty1 --ifstarted stop >/dev/null 2>&1",
			"rc-service fgetty.tty1 --ifstarted stop >/dev/null 2>&1",
			NULL
		};
		for (int i = 0; cmds[i]; i++) (void)system(cmds[i]);
	}
	if (have_cmd("systemctl"))
		(void)system("systemctl stop getty@tty1.service autovt@tty1.service >/dev/null 2>&1");
	if (have_cmd("pkill")) {
		/* Best-effort: stop common tty1 login/getty programs without killing everything on the tty. */
		const char *cmds[] = {
			"pkill -x agetty >/dev/null 2>&1",
			"pkill -x getty >/dev/null 2>&1",
			"pkill -x fgetty >/dev/null 2>&1",
			"pkill -x login >/dev/null 2>&1",
			NULL
		};
		for (int i = 0; cmds[i]; i++) (void)system(cmds[i]);
	}

	clear_tty1_console();
}

static volatile sig_atomic_t g_terminate = 0;
static volatile sig_atomic_t g_term_signal = 0;
static int g_signal_pipe[2] = { -1, -1 };

static void on_term_signal(int sig) {
	g_terminate = 1;
	g_term_signal = sig;
	if (g_signal_pipe[1] >= 0) {
		char byte = (char)sig;
		(void)write(g_signal_pipe[1], &byte, 1);
	}
}

/* Wake wait_for_session() when the session child exits. */
static void on_sigchld(int sig) {
	if (g_signal_pipe[1] >= 0) {
		char byte = (char)sig;
		(void)write(g_signal_pipe[1], &byte, 1);
	}
}

static int create_signal_pipe(void) {
	if (pipe2(g_signal_pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
		perror("jtgreeter: pipe2");
		return -1;
	}
	return 0;
}

/* Wait without blocking signal handling so termination reaches the session. */
static int wait_for_session(pid_t pid, int *status) {
	for (;;) {
		pid_t r = waitpid(pid, status, WNOHANG);
		if (r == pid) return 0;
		if (r < 0) {
			if (errno == EINTR) continue;
			perror("jtgreeter: waitpid");
			return -1;
		}

		if (g_terminate && g_term_signal) {
			int sig = (int)g_term_signal;
			g_term_signal = 0;
			if (kill(pid, sig) < 0 && errno != ESRCH)
				perror("jtgreeter: kill");
		}

		struct pollfd pfd = { .fd = g_signal_pipe[0], .events = POLLIN };
		int pr = poll(&pfd, 1, -1);
		if (pr < 0) {
			if (errno == EINTR) continue;
			perror("jtgreeter: poll");
			return -1;
		}
		if (pr > 0) {
			char buf[32];
			while (read(g_signal_pipe[0], buf, sizeof(buf)) > 0) {}
		}
	}
}

/* Callers must first destroy clients and remove their signal listeners. */
static void destroy_greeter_compositor(struct server *srv) {
	if (srv->rainbow_timer) {
		wl_event_source_remove(srv->rainbow_timer);
		srv->rainbow_timer = NULL;
	}
	if (srv->scene) wlr_scene_node_destroy(&srv->scene->tree.node);
	if (srv->backend) wlr_backend_destroy(srv->backend);
	if (srv->xkb_ctx) xkb_context_unref(srv->xkb_ctx);
	wl_display_destroy(srv->wl_display);
	if (srv->allocator) wlr_allocator_destroy(srv->allocator);
	if (srv->renderer) wlr_renderer_destroy(srv->renderer);
}

static int run_greeter_once(void) {
	struct server_g sg = {0};
	struct server *srv = &sg.srv;

	ensure_greeter_runtime_dir();

	srv->wl_display = wl_display_create();
	if (!srv->wl_display) {
		fprintf(stderr, "jtgreeter: failed to create wl_display\n");
		return 1;
	}

	srv->backend = wlr_backend_autocreate(wl_display_get_event_loop(srv->wl_display), &srv->session);
	if (!srv->backend) {
		fprintf(stderr, "jtgreeter: failed to create backend\n");
		wl_display_destroy(srv->wl_display);
		return 1;
	}

	srv->renderer = wlr_renderer_autocreate(srv->backend);
	if (!srv->renderer) {
		fprintf(stderr, "jtgreeter: failed to create renderer\n");
		wlr_backend_destroy(srv->backend);
		wl_display_destroy(srv->wl_display);
		return 1;
	}
	wlr_renderer_init_wl_display(srv->renderer, srv->wl_display);

	srv->allocator = wlr_allocator_autocreate(srv->backend, srv->renderer);
	if (!srv->allocator) {
		fprintf(stderr, "jtgreeter: failed to create allocator\n");
		wlr_renderer_destroy(srv->renderer);
		wlr_backend_destroy(srv->backend);
		wl_display_destroy(srv->wl_display);
		return 1;
	}

	wlr_compositor_create(srv->wl_display, 5, srv->renderer);
	wlr_subcompositor_create(srv->wl_display);
	wlr_data_device_manager_create(srv->wl_display);

	srv->output_layout = wlr_output_layout_create(srv->wl_display);
	wl_list_init(&srv->outputs);
	sg.new_output.notify = new_output_notify;
	wl_signal_add(&srv->backend->events.new_output, &sg.new_output);

	srv->scene = wlr_scene_create();
	srv->scene_layout = wlr_scene_attach_output_layout(srv->scene, srv->output_layout);

	wl_list_init(&srv->keyboards);
	srv->new_input.notify = server_new_input;
	wl_signal_add(&srv->backend->events.new_input, &srv->new_input);

	srv->seat = wlr_seat_create(srv->wl_display, "seat0");
	srv->request_set_selection.notify = server_request_set_selection;
	wl_signal_add(&srv->seat->events.request_set_selection, &srv->request_set_selection);

	srv->xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	ui_init(&srv->ui, "");
	discover_sessions(&srv->ui);
	session_state_load(&srv->ui);
	srv->running = true;
	srv->launch_jtlabwc = false;
	srv->pamh = NULL;

	const char *socket = wl_display_add_socket_auto(srv->wl_display);
	if (!socket) {
		fprintf(stderr, "jtgreeter: failed to add Wayland socket (check XDG_RUNTIME_DIR)\n");
		if (srv->new_input.link.prev && srv->new_input.link.next)
			wl_list_remove(&srv->new_input.link);
		if (sg.new_output.link.prev && sg.new_output.link.next)
			wl_list_remove(&sg.new_output.link);
		if (srv->request_set_selection.link.prev && srv->request_set_selection.link.next)
			wl_list_remove(&srv->request_set_selection.link);
		wl_display_destroy_clients(srv->wl_display);
		destroy_greeter_compositor(srv);
		return 1;
	}

	if (!wlr_backend_start(srv->backend)) {
		fprintf(stderr, "jtgreeter: failed to start backend\n");
		if (srv->new_input.link.prev && srv->new_input.link.next)
			wl_list_remove(&srv->new_input.link);
		if (sg.new_output.link.prev && sg.new_output.link.next)
			wl_list_remove(&sg.new_output.link);
		if (srv->request_set_selection.link.prev && srv->request_set_selection.link.next)
			wl_list_remove(&srv->request_set_selection.link);
		wl_display_destroy_clients(srv->wl_display);
		destroy_greeter_compositor(srv);
		return 1;
	}

	setenv("WAYLAND_DISPLAY", socket, true);
	wlr_log(WLR_INFO, "jtgreeter running on WAYLAND_DISPLAY=%s", socket);

	if (rainbow_mode)
		rainbow_timer_start(srv);

	while (srv->running && !g_terminate) {
		if (rainbow_poll_config()) {
			if (rainbow_mode)
				rainbow_timer_start(srv);
			else
				rainbow_timer_stop(srv);
			schedule_rainbow_frames(srv);
		}
		wl_display_flush_clients(srv->wl_display);
		wl_event_loop_dispatch(wl_display_get_event_loop(srv->wl_display), 16);
	}
	if (g_terminate) {
		srv->running = false;
		srv->launch_jtlabwc = false;
	}

	char user_to_launch[128] = {0};
	snprintf(user_to_launch, sizeof(user_to_launch), "%s", srv->ui.username);
	bool do_launch = srv->launch_jtlabwc;
	pam_handle_t *pamh = srv->pamh;

	char session_key[sizeof(srv->ui.sessions[0].key)];
	char session_desktop[sizeof(srv->ui.sessions[0].desktop)];
	char session_exec[sizeof(srv->ui.sessions[0].exec)];
	snprintf(session_key, sizeof(session_key), "%s",
		srv->ui.session_count > 0 ? srv->ui.sessions[srv->ui.session_index].key : "jtlabwc");
	snprintf(session_desktop, sizeof(session_desktop), "%s",
		srv->ui.session_count > 0 ? srv->ui.sessions[srv->ui.session_index].desktop : "jtlabwc");
	snprintf(session_exec, sizeof(session_exec), "%s",
		srv->ui.session_count > 0 ? srv->ui.sessions[srv->ui.session_index].exec : "jtlabwc");
	if (do_launch)
		session_state_save(&srv->ui);

	/* Tear down greeter compositor to release DRM/VT/seat before launching user session. */
	wl_display_destroy_clients(srv->wl_display);
	unsetenv("WAYLAND_DISPLAY");

	/* Remove listeners registered on backend/seat signals before destroying them. */
	if (srv->new_input.link.prev && srv->new_input.link.next)
		wl_list_remove(&srv->new_input.link);
	if (sg.new_output.link.prev && sg.new_output.link.next)
		wl_list_remove(&sg.new_output.link);
	if (srv->request_set_selection.link.prev && srv->request_set_selection.link.next)
		wl_list_remove(&srv->request_set_selection.link);

	destroy_greeter_compositor(srv);

	/* During handoff to user session, prevent tty1 getty/login prompt flash. */
	if (do_launch) {
		stop_tty1_getty_runtime();
	}

	if (do_launch && pamh) {
		char err[256] = {0};
		if (!ui_pam_open_session(pamh, err, sizeof(err))) {
			fprintf(stderr, "jtgreeter: failed to open PAM session: %s\n", err[0] ? err : "unknown error");
			/* ui_pam_open_session ends pamh on failure */
			return 1;
		}

		/* Best-effort: ensure user runtime dir exists before dropping privileges in child. */
		struct passwd *pw_launch = getpwnam(user_to_launch);
		if (pw_launch) {
			char xdg_dir[128];
			snprintf(xdg_dir, sizeof(xdg_dir), "/run/user/%d", (int)pw_launch->pw_uid);
			mkdir("/run/user", 0755);
			if (mkdir(xdg_dir, 0700) == 0 || errno == EEXIST) {
				chown(xdg_dir, pw_launch->pw_uid, pw_launch->pw_gid);
				chmod(xdg_dir, 0700);
			}
		}

		char **pam_env = pam_getenvlist(pamh);

		pid_t pid = fork();
		if (pid < 0) {
			perror("jtgreeter: fork");
			if (pam_env) {
				for (char **e = pam_env; *e; e++) free(*e);
				free(pam_env);
			}
			ui_pam_login_end(pamh);
			return 1;
		} else if (pid == 0) {
			/* Session child: set up session/tty, drop privileges, exec the selected session. */
			signal(SIGTERM, SIG_DFL);
			signal(SIGINT, SIG_DFL);
			signal(SIGHUP, SIG_DFL);
			/* Ignored dispositions survive exec(); restore the default for the user session. */
			signal(SIGPIPE, SIG_DFL);
			setsid();

			/* Give the user session a controlling tty on tty1 (helps logind/DRM handoff). */
			int ttyfd = open("/dev/tty1", O_RDWR | O_NOCTTY);
			if (ttyfd >= 0) {
				(void)dup2(ttyfd, STDIN_FILENO);
				if (ttyfd > STDERR_FILENO) close(ttyfd);
				(void)ioctl(STDIN_FILENO, TIOCSCTTY, 0);
			}

			setenv("XDG_SEAT", "seat0", 0);
			setenv("XDG_VTNR", "1", 0);

			exec_session_as_user(user_to_launch, pam_env, session_key, session_desktop, session_exec);
			_exit(127);
		} else {
			int status = 0;
			(void)wait_for_session(pid, &status);
			if (pam_env) {
				for (char **e = pam_env; *e; e++) free(*e);
				free(pam_env);
			}
			ui_pam_login_end(pamh);
			if (WIFEXITED(status) && WEXITSTATUS(status) != 0) {
				fprintf(stderr, "jtgreeter: user session exited with status %d\n", WEXITSTATUS(status));
			} else if (WIFSIGNALED(status)) {
				fprintf(stderr, "jtgreeter: user session terminated by signal %d\n", WTERMSIG(status));
			}
			return 0; /* session ended: caller can restart greeter */
		}
	}

	if (pamh) {
		pam_end(pamh, PAM_SUCCESS);
	}
	return 0;
}

static int run_greeter_mode(char **argv) {
	wlr_log_init(WLR_INFO, NULL);
	/* Behave like a display manager: after a user session exits, show greeter again. */
	for (;;) {
		if (g_terminate) return 0;
		int rc = run_greeter_once();
		if (g_terminate) return 0;
		if (rc != 0) return rc;
		/* Re-exec instead of looping in place: a fresh process reclaims the
		 * renderer, font and driver caches accumulated over the session. */
		execv("/proc/self/exe", argv);
		if (argv[0] && strchr(argv[0], '/'))
			execv(argv[0], argv);
		perror("jtgreeter: re-exec");
		/* Only reached if re-exec failed; avoid a tight respawn loop. */
		sleep(1);
	}
}

static void usage(const char *argv0) {
	fprintf(stderr,
		"Usage: %s [--lock] [--accent #RRGGBB] [rainbow|--rainbow]\n"
		"  --lock           Run as lockscreen in an existing Wayland session\n"
		"  --accent COLOR   Accent color (e.g. #E8A03C), like jtspeedtest\n"
		"  rainbow          Cycle accent colors (--rainbow also works)\n"
		"                   Persist with rainbow=on/off in /etc/jt/rainbow.conf\n",
		argv0);
}

static void preload_jt_binaries(void) {
	pid_t pid = fork();
	if (pid < 0) return;
	if (pid > 0) {
		/* Reap intermediate child so no zombie is left. */
		while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
		return;
	}
	if (fork() > 0) _exit(0); /* detach: grandchild continues, init reaps it */

	(void)setsid();
	(void)setpriority(PRIO_PROCESS, 0, 10);
	signal(SIGTERM, SIG_DFL);
	signal(SIGINT, SIG_DFL);
	signal(SIGHUP, SIG_DFL);
	signal(SIGPIPE, SIG_IGN);

	DIR *dir = opendir("/usr/local/bin");
	if (!dir) _exit(0);

	char buf[64 * 1024];
	struct dirent *ent;
	while ((ent = readdir(dir)) != NULL) {
		if (strncmp(ent->d_name, "jt", 2) != 0) continue;
		char path[PATH_MAX];
		int n = snprintf(path, sizeof(path), "/usr/local/bin/%s", ent->d_name);
		if (n < 0 || (size_t)n >= sizeof(path)) continue;

		struct stat st;
		if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) continue;

		int fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0) continue;
#ifdef POSIX_FADV_WILLNEED
		(void)posix_fadvise(fd, 0, 0, POSIX_FADV_WILLNEED);
#endif
		while (read(fd, buf, sizeof(buf)) > 0) {}
		close(fd);
	}
	closedir(dir);
	_exit(0);
}

int main(int argc, char **argv) {
	/* accent_cli() removes handled options from argv in place; keep the
	 * original argument vector for the post-session re-exec. */
	char **reexec_argv = argv;
	char **argv_copy = calloc((size_t)argc + 1, sizeof(char *));
	if (argv_copy) {
		memcpy(argv_copy, argv, ((size_t)argc + 1) * sizeof(char *));
		reexec_argv = argv_copy;
	}
	bool lock_mode = false;
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--lock")) lock_mode = true;
	}
	accent_cli(&argc, argv, lock_mode);
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
			usage(argv[0]);
			return 0;
		}
	}
	if (lock_mode) {
		return run_lock_mode(argc, argv);
	}

	/* Greeter/DM mode: run as root on a VT/seat, start user sessions with PAM. */
	if (create_signal_pipe() < 0) return 1;

	struct sigaction sa = {0};
	sa.sa_handler = on_term_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);

	/* Ignore SIGPIPE; reap children promptly if any unexpected child handling occurs. */
	signal(SIGPIPE, SIG_IGN);

	/* Warm page cache for installed jt* tools so user sessions start faster. */
	preload_jt_binaries();

	struct sigaction sa_chld = {0};
	sa_chld.sa_handler = on_sigchld;
	sigemptyset(&sa_chld.sa_mask);
	sa_chld.sa_flags = SA_NOCLDSTOP | SA_RESTART;
	sigaction(SIGCHLD, &sa_chld, NULL);

	return run_greeter_mode(reexec_argv);
}

#include <strings.h>
#include <sys/stat.h>

char jt_font_family[128] = FONT_FAMILY_DEFAULT;

unsigned accent_rgb = 0xE8A03C;
unsigned accent_hi_rgb = 0xF2B25C;
unsigned accent_lo_rgb = 0xCE8A2F;
unsigned on_accent_rgb = 0x14100A;
unsigned accent_base_rgb = 0xE8A03C;
int rainbow_mode = 0;
double rainbow_start = 0.0;

time_t rainbow_conf_sec = (time_t)-1;
long rainbow_conf_nsec = -1;
off_t rainbow_conf_size = (off_t)-1;

int
rainbow_load_default(void)
{
	int on = 0;
	FILE *f = fopen(RAINBOW_CONF_PATH, "r");
	if (f) {
		char buf[64];
		if (fgets(buf, sizeof(buf), f)) {
			char *nl = strpbrk(buf, "\r\n");
			if (nl) *nl = '\0';
			static const char prefix[] = "rainbow=";
			if (!strncmp(buf, prefix, sizeof(prefix) - 1)) {
				const char *value = buf + sizeof(prefix) - 1;
				if (!strcmp(value, "on"))
					on = 1;
				else if (!strcmp(value, "off"))
					on = 0;
			}
		}
		fclose(f);
	}
	rainbow_set(on, ui_mono_sec());
	return on;
}

void
rainbow_conf_snapshot(void)
{
	struct stat st;
	if (stat(RAINBOW_CONF_PATH, &st) == 0) {
		rainbow_conf_sec = st.st_mtim.tv_sec;
		rainbow_conf_nsec = st.st_mtim.tv_nsec;
		rainbow_conf_size = st.st_size;
	} else {
		rainbow_conf_sec = (time_t)-1;
		rainbow_conf_nsec = -1;
		rainbow_conf_size = (off_t)-1;
	}
}

int
rainbow_poll_config(void)
{
	struct stat st;
	if (stat(RAINBOW_CONF_PATH, &st) != 0) {
		if (rainbow_conf_sec == (time_t)-1)
			return 0;
		rainbow_conf_snapshot();
		rainbow_set(0, ui_mono_sec());
		return 1;
	}
	if (rainbow_conf_sec == st.st_mtim.tv_sec &&
	    rainbow_conf_nsec == st.st_mtim.tv_nsec &&
	    rainbow_conf_size == st.st_size)
		return 0;

	rainbow_conf_snapshot();
	rainbow_load_default();
	return 1;
}

#include <wayland-client.h>
#include "build/proto/ext-session-lock-v1-client-protocol.h"

#include <xkbcommon/xkbcommon.h>
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#define LOCK_NBUFS 2

int run_lock_mode(int argc, char **argv);

struct lock_client;

struct lock_seat {
	struct wl_list link;
	struct lock_client *client;
	uint32_t name;
	struct wl_seat *seat;
	struct wl_keyboard *keyboard;
};

struct lock_buf {
	struct wl_buffer *buffer;
	void *data;
	size_t size;
	int width, height;
	bool busy;
};

struct lock_surface {
	struct wl_list link;
	struct lock_client *client;
	uint32_t output_name;
	struct wl_output *output;
	struct wl_surface *surface;
	struct ext_session_lock_surface_v1 *lock_surface;
	struct wl_callback *frame_cb;
	int width, height;
	bool configured;
	bool needs_draw;
	struct lock_buf bufs[LOCK_NBUFS];
};

struct lock_client {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_compositor *compositor;
	struct wl_shm *shm;
	uint32_t compositor_name;
	uint32_t shm_name;
	uint32_t lock_mgr_name;
	struct ext_session_lock_manager_v1 *lock_mgr;
	struct ext_session_lock_v1 *lock;
	struct wl_list seats; /* lock_seat.link */
	struct xkb_context *xkb_ctx;
	struct xkb_keymap *xkb_keymap;
	struct xkb_state *xkb_state;

	struct ui_state ui;
	bool running;
	bool locked;
	bool unlock_requested;
	char user[128];
	struct wl_list surfaces; /* lock_surface.link */
};

static int lock_create_shm_file(size_t size) {
	int fd = memfd_create("jtgreeter-lock", MFD_CLOEXEC);
	if (fd < 0) return -1;
	if (ftruncate(fd, (off_t)size) < 0) { close(fd); return -1; }
	return fd;
}

static void lock_buf_destroy(struct lock_buf *b) {
	if (b->buffer) { wl_buffer_destroy(b->buffer); b->buffer = NULL; }
	if (b->data && b->data != MAP_FAILED) { munmap(b->data, b->size); b->data = NULL; }
	b->size = 0;
	b->width = b->height = 0;
	b->busy = false;
}

static void lock_buffer_release(void *data, struct wl_buffer *buffer) {
	(void)buffer;
	struct lock_buf *b = data;
	b->busy = false;
}
static const struct wl_buffer_listener buffer_listener = { .release = lock_buffer_release };

static int lock_buf_ensure(struct lock_surface *ls, struct lock_buf *b, int w, int h) {
	int stride = w * 4;
	size_t size = (size_t)stride * (size_t)h;
	if (b->buffer && b->width == w && b->height == h && b->size == size)
		return 0;
	lock_buf_destroy(b);
	int fd = lock_create_shm_file(size);
	if (fd < 0) return -1;
	b->data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (b->data == MAP_FAILED) { b->data = NULL; close(fd); return -1; }
	struct wl_shm_pool *pool = wl_shm_create_pool(ls->client->shm, fd, (int)size);
	b->buffer = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
	wl_shm_pool_destroy(pool);
	close(fd);
	if (!b->buffer) { munmap(b->data, size); b->data = NULL; return -1; }
	b->size = size;
	b->width = w;
	b->height = h;
	b->busy = false;
	wl_buffer_add_listener(b->buffer, &buffer_listener, b);
	return 0;
}

static struct lock_buf *lock_buf_acquire(struct lock_surface *ls) {
	for (int i = 0; i < LOCK_NBUFS; i++) {
		if (!ls->bufs[i].busy) {
			if (lock_buf_ensure(ls, &ls->bufs[i], ls->width, ls->height) == 0)
				return &ls->bufs[i];
		}
	}
	return NULL;
}

static void lock_frame_done(void *data, struct wl_callback *cb, uint32_t time);
static const struct wl_callback_listener frame_listener = { .done = lock_frame_done };

static void lock_surface_draw(struct lock_surface *ls) {
	if (!ls->configured || ls->width <= 0 || ls->height <= 0) return;
	/* if a frame callback is pending, defer until compositor asks for next frame */
	if (ls->frame_cb) { ls->needs_draw = true; return; }

	struct lock_buf *b = lock_buf_acquire(ls);
	if (!b) {
		/* all buffers busy; try again after next dispatch/release */
		ls->needs_draw = true;
		return;
	}

	int stride = ls->width * 4;
	cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32,
		ls->width, ls->height, stride);
	cairo_t *cr = cairo_create(cs);
	accent_tick(ui_mono_sec());
	ui_draw(cr, &ls->client->ui, ls->width, ls->height);
	cairo_destroy(cr);
	cairo_surface_destroy(cs);

	wl_surface_attach(ls->surface, b->buffer, 0, 0);
	wl_surface_damage_buffer(ls->surface, 0, 0, ls->width, ls->height);

	ls->frame_cb = wl_surface_frame(ls->surface);
	wl_callback_add_listener(ls->frame_cb, &frame_listener, ls);

	wl_surface_commit(ls->surface);
	b->busy = true;
	ls->needs_draw = false;
}

static void lock_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
	(void)time;
	struct lock_surface *ls = data;
	if (ls->frame_cb == cb) ls->frame_cb = NULL;
	wl_callback_destroy(cb);
	/* Only repaint when something changed; the main loop drives the slow
	 * idle animation instead of chaining frames at refresh rate. */
	if (ls->needs_draw) lock_surface_draw(ls);
}

static void lock_surface_configure(void *data, struct ext_session_lock_surface_v1 *lock_surface,
		uint32_t serial, uint32_t width, uint32_t height) {
	struct lock_surface *ls = data;
	ls->width = (int)width; ls->height = (int)height; ls->configured = true;
	ext_session_lock_surface_v1_ack_configure(lock_surface, serial);
	/* Buffers are recreated on demand when the size changes. */
	ls->needs_draw = true;
	lock_surface_draw(ls);
}
static const struct ext_session_lock_surface_v1_listener lock_surface_listener = {
	.configure = lock_surface_configure,
};

static void lock_surface_destroy(struct lock_surface *ls) {
	if (ls->frame_cb) wl_callback_destroy(ls->frame_cb);
	if (ls->lock_surface) ext_session_lock_surface_v1_destroy(ls->lock_surface);
	if (ls->surface) wl_surface_destroy(ls->surface);
	if (ls->output) wl_output_destroy(ls->output);
	for (int i = 0; i < LOCK_NBUFS; i++) lock_buf_destroy(&ls->bufs[i]);
}

static void lock_surface_create(struct lock_client *c, struct lock_surface *ls) {
	if (!c->compositor || !c->lock || ls->surface) return;
	ls->surface = wl_compositor_create_surface(c->compositor);
	if (!ls->surface) return;
	ls->lock_surface = ext_session_lock_v1_get_lock_surface(c->lock,
		ls->surface, ls->output);
	if (!ls->lock_surface) {
		wl_surface_destroy(ls->surface);
		ls->surface = NULL;
		return;
	}
	ext_session_lock_surface_v1_add_listener(ls->lock_surface,
		&lock_surface_listener, ls);
}

static void create_lock_surfaces(struct lock_client *c) {
	struct lock_surface *ls;
	wl_list_for_each(ls, &c->surfaces, link)
		lock_surface_create(c, ls);
}

static void lock_seat_destroy(struct lock_seat *seat) {
	if (seat->keyboard) wl_keyboard_destroy(seat->keyboard);
	if (seat->seat) wl_seat_destroy(seat->seat);
}

static void lock_handle_locked(void *data, struct ext_session_lock_v1 *lock) {
	(void)lock;
	struct lock_client *c = data;
	c->locked = true;
}
static void lock_handle_finished(void *data, struct ext_session_lock_v1 *lock) {
	(void)lock;
	struct lock_client *c = data;
	if (!c->locked)
		fprintf(stderr, "jtgreeter: session lock could not be acquired\n");
	c->running = false;
}
static const struct ext_session_lock_v1_listener lock_listener = {
	.locked = lock_handle_locked,
	.finished = lock_handle_finished,
};

static void redraw_all(struct lock_client *c) {
	struct lock_surface *ls;
	wl_list_for_each(ls, &c->surfaces, link) lock_surface_draw(ls);
}

static void schedule_redraw_all(struct lock_client *c) {
	struct lock_surface *ls;
	wl_list_for_each(ls, &c->surfaces, link) {
		ls->needs_draw = true;
		if (!ls->frame_cb) lock_surface_draw(ls);
	}
}

static void try_unlock(struct lock_client *c) {
	if (c->ui.authenticating || c->ui.success) return;
	if (!c->ui.password[0]) {
		snprintf(c->ui.message, sizeof(c->ui.message), "Enter password");
		c->ui.msg_color = C_RED; c->ui.msg_set = true;
		schedule_redraw_all(c);
		return;
	}
	c->ui.authenticating = true;
	snprintf(c->ui.message, sizeof(c->ui.message), "Authenticating...");
	c->ui.msg_color = C_DIM; c->ui.msg_set = true;
	schedule_redraw_all(c); wl_display_flush(c->display);

	char err[256] = {0};
	bool ok = ui_pam_auth(c->user, c->ui.password, err, sizeof(err));
	c->ui.authenticating = false;
	memset(c->ui.password, 0, sizeof(c->ui.password));
	if (ok) {
		c->ui.success = true;
		snprintf(c->ui.message, sizeof(c->ui.message), "Unlocked");
		c->ui.msg_color = C_GREEN; c->ui.msg_set = true;
		schedule_redraw_all(c);
		wl_display_flush(c->display);
		/* Unlocking must happen outside wl_display_dispatch(): this runs
		 * from a keyboard callback and nested roundtrips can deadlock. */
		c->unlock_requested = true;
	} else {
		snprintf(c->ui.message, sizeof(c->ui.message), "%s", err[0] ? err : "Authentication failed");
		c->ui.msg_color = C_RED; c->ui.msg_set = true;
		schedule_redraw_all(c);
	}
}

static void handle_key(struct lock_client *c, xkb_keysym_t sym) {
	if (c->ui.success) return;
	if (sym == XKB_KEY_Escape) {
		memset(c->ui.password, 0, sizeof(c->ui.password));
		c->ui.msg_set = false;
	} else if (sym == XKB_KEY_Tab) {
		c->ui.focus = FIELD_PASS; /* user fixed in lock mode */
	} else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
		try_unlock(c);
	} else if (sym == XKB_KEY_BackSpace) {
		size_t n = strlen(c->ui.password);
		/* Characters are inserted as UTF-8; don't leave a dangling lead byte. */
		while (n > 0 && ((unsigned char)c->ui.password[n-1] & 0xC0) == 0x80) n--;
		if (n > 0) n--;
		c->ui.password[n] = '\0';
	} else {
		char ch[8];
		int n = xkb_keysym_to_utf8(sym, ch, sizeof(ch));
		if (n > 1) {
			size_t cur = strlen(c->ui.password);
			if (cur + (size_t)(n-1) < sizeof(c->ui.password)-1) {
				memcpy(c->ui.password + cur, ch, (size_t)(n-1));
				c->ui.password[cur + (size_t)(n-1)] = '\0';
			}
		}
	}
}

static void kbd_keymap(void *data, struct wl_keyboard *kbd, uint32_t fmt, int32_t fd, uint32_t size) {
	(void)kbd; struct lock_client *c = data;
	if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
	char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map == MAP_FAILED) { close(fd); return; }
	struct xkb_keymap *km = xkb_keymap_new_from_string(c->xkb_ctx, map,
		XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
	munmap(map, size); close(fd);
	if (!km) return;
	struct xkb_state *st = xkb_state_new(km);
	if (c->xkb_keymap) xkb_keymap_unref(c->xkb_keymap);
	if (c->xkb_state) xkb_state_unref(c->xkb_state);
	c->xkb_keymap = km; c->xkb_state = st;
}
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *surf, struct wl_array *keys) {
	(void)d;(void)k;(void)s;(void)surf;(void)keys;
}
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *surf) { (void)d;(void)k;(void)s;(void)surf; }
static void kbd_key(void *data, struct wl_keyboard *kbd, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
	(void)kbd;(void)serial;(void)time; struct lock_client *c = data;
	if (!c->xkb_state || state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
	xkb_keysym_t sym = xkb_state_key_get_one_sym(c->xkb_state, key + 8);
	handle_key(c, sym);
	schedule_redraw_all(c);
}
static void kbd_modifiers(void *data, struct wl_keyboard *kbd, uint32_t s,
		uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
	(void)kbd;(void)s; struct lock_client *c = data;
	if (c->xkb_state) xkb_state_update_mask(c->xkb_state, dep, lat, lock, 0, 0, grp);
}
static void kbd_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t del) { (void)d;(void)k;(void)r;(void)del; }
static const struct wl_keyboard_listener kbd_listener = {
	.keymap=kbd_keymap,.enter=kbd_enter,.leave=kbd_leave,.key=kbd_key,.modifiers=kbd_modifiers,.repeat_info=kbd_repeat
};

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
	struct lock_seat *ls = data;
	struct lock_client *c = ls->client;
	if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !ls->keyboard) {
		ls->keyboard = wl_seat_get_keyboard(seat);
		if (ls->keyboard)
			wl_keyboard_add_listener(ls->keyboard, &kbd_listener, c);
	} else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && ls->keyboard) {
		wl_keyboard_destroy(ls->keyboard);
		ls->keyboard = NULL;
	}
}
static void lock_seat_name(void *d, struct wl_seat *s, const char *n) { (void)d;(void)s;(void)n; }
static const struct wl_seat_listener seat_listener = { .capabilities=seat_caps, .name=lock_seat_name };

static void registry_global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
	struct lock_client *c = data;
	if (strcmp(iface, wl_compositor_interface.name) == 0) {
		if (c->compositor) return;
		c->compositor = wl_registry_bind(reg, name, &wl_compositor_interface,
			ver < 4 ? ver : 4);
		c->compositor_name = name;
	} else if (strcmp(iface, wl_shm_interface.name) == 0) {
		if (c->shm) return;
		c->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
		c->shm_name = name;
	} else if (strcmp(iface, wl_seat_interface.name) == 0) {
		struct lock_seat *seat = calloc(1, sizeof(*seat));
		if (!seat) return;
		seat->client = c;
		seat->name = name;
		seat->seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
		if (!seat->seat) { free(seat); return; }
		wl_seat_add_listener(seat->seat, &seat_listener, seat);
		wl_list_insert(&c->seats, &seat->link);
	} else if (strcmp(iface, ext_session_lock_manager_v1_interface.name) == 0) {
		if (c->lock_mgr) return;
		c->lock_mgr = wl_registry_bind(reg, name,
			&ext_session_lock_manager_v1_interface, 1);
		c->lock_mgr_name = name;
	} else if (strcmp(iface, wl_output_interface.name) == 0) {
		struct wl_output *out = wl_registry_bind(reg, name, &wl_output_interface, ver < 2 ? ver : 2);
		struct lock_surface *ls = calloc(1, sizeof(*ls));
		if (!ls) { wl_output_destroy(out); return; }
		ls->client = c; ls->output = out; ls->output_name = name;
		wl_list_insert(&c->surfaces, &ls->link);
		lock_surface_create(c, ls);
	}
}

static void registry_remove(void *data, struct wl_registry *reg, uint32_t name) {
	(void)reg;
	struct lock_client *c = data;
	struct lock_surface *ls, *ls_tmp;
	wl_list_for_each_safe(ls, ls_tmp, &c->surfaces, link) {
		if (ls->output_name != name) continue;
		wl_list_remove(&ls->link);
		lock_surface_destroy(ls);
		free(ls);
		return;
	}
	struct lock_seat *seat, *seat_tmp;
	wl_list_for_each_safe(seat, seat_tmp, &c->seats, link) {
		if (seat->name != name) continue;
		wl_list_remove(&seat->link);
		lock_seat_destroy(seat);
		free(seat);
		return;
	}
	if (c->compositor_name == name || c->shm_name == name ||
	    c->lock_mgr_name == name)
		c->running = false;
}
static const struct wl_registry_listener registry_listener = { .global=registry_global, .global_remove=registry_remove };

static void lock_client_cleanup(struct lock_client *c) {
	struct lock_surface *s, *tmp;
	wl_list_for_each_safe(s, tmp, &c->surfaces, link) {
		wl_list_remove(&s->link);
		lock_surface_destroy(s);
		free(s);
	}
	if (c->lock) {
		/* The protocol requires unlock_and_destroy once the lock is active. */
		if (c->locked) ext_session_lock_v1_unlock_and_destroy(c->lock);
		else ext_session_lock_v1_destroy(c->lock);
	}
	struct lock_seat *seat, *seat_tmp;
	wl_list_for_each_safe(seat, seat_tmp, &c->seats, link) {
		wl_list_remove(&seat->link);
		lock_seat_destroy(seat);
		free(seat);
	}
	if (c->xkb_state) xkb_state_unref(c->xkb_state);
	if (c->xkb_keymap) xkb_keymap_unref(c->xkb_keymap);
	if (c->xkb_ctx) xkb_context_unref(c->xkb_ctx);
	if (c->lock_mgr) ext_session_lock_manager_v1_destroy(c->lock_mgr);
	if (c->shm) wl_shm_destroy(c->shm);
	if (c->compositor) wl_compositor_destroy(c->compositor);
	if (c->registry) wl_registry_destroy(c->registry);
	if (c->display) wl_display_disconnect(c->display);
	c->display = NULL;
}

int run_lock_mode(int argc, char **argv) {
	(void)argc; (void)argv;
	struct lock_client c = {0};
	wl_list_init(&c.surfaces);
	wl_list_init(&c.seats);
	c.running = true;
	c.xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct passwd *pw = getpwuid(getuid());
	snprintf(c.user, sizeof(c.user), "%s", pw ? pw->pw_name : "");
	ui_init(&c.ui, c.user);
	c.ui.focus = FIELD_PASS;

	c.display = wl_display_connect(NULL);
	if (!c.display) {
		fprintf(stderr, "jtgreeter --lock: cannot connect to Wayland display\n");
		lock_client_cleanup(&c);
		return 1;
	}
	c.registry = wl_display_get_registry(c.display);
	wl_registry_add_listener(c.registry, &registry_listener, &c);
	wl_display_roundtrip(c.display);

	if (!c.lock_mgr || !c.compositor || !c.shm) {
		fprintf(stderr, "jtgreeter --lock: compositor lacks ext-session-lock-v1, shm, or compositor globals\n");
		lock_client_cleanup(&c);
		return 1;
	}

	c.lock = ext_session_lock_manager_v1_lock(c.lock_mgr);
	ext_session_lock_v1_add_listener(c.lock, &lock_listener, &c);

	create_lock_surfaces(&c);
	wl_display_flush(c.display);

	while (c.running && c.display) {
		/* jtsettings/jtgreeterctl write the shared switch at runtime; pick up
		 * changes here without needing a greeter control socket. */
		rainbow_poll_config();
		/* Only ask for a repaint when the quantized hue changed. */
		if (rainbow_mode && accent_tick(ui_mono_sec()))
			schedule_redraw_all(&c);
		if (c.unlock_requested) {
			c.unlock_requested = false;
			wl_display_roundtrip(c.display);
			if (c.lock) {
				ext_session_lock_v1_unlock_and_destroy(c.lock);
				c.lock = NULL;
				c.locked = false;
			}
			wl_display_roundtrip(c.display);
			break;
		}

		/* if we need to draw and no frame callback pending, try now (e.g. after buffer release) */
		struct lock_surface *it;
		wl_list_for_each(it, &c.surfaces, link) {
			if (it->needs_draw && !it->frame_cb) lock_surface_draw(it);
		}

		if (wl_display_flush(c.display) < 0 && errno != EAGAIN) break;

		int timeout = -1;
		wl_list_for_each(it, &c.surfaces, link) {
			if (it->needs_draw) { timeout = 16; break; }
		}
		/* Animation: if no surface needs an immediate repaint, tick slowly
		 * (rainbow is polled separately above). */
		bool any_configured = false;
		wl_list_for_each(it, &c.surfaces, link) if (it->configured) any_configured = true;
		/* Wake often enough to notice a shared rainbow toggle even when all
		 * frame callbacks are outstanding. */
		if (rainbow_mode && (timeout < 0 || timeout > RAINBOW_TICK_MS))
			timeout = RAINBOW_TICK_MS;
		if (any_configured && timeout < 0)
			timeout = 250; /* slow idle tick for the caret blink / dust */

		struct pollfd pfd = { .fd = wl_display_get_fd(c.display), .events = POLLIN };
		if (wl_display_flush(c.display) < 0 && errno == EAGAIN) pfd.events |= POLLOUT;
		int ret = poll(&pfd, 1, timeout);
		if (ret < 0) { if (errno == EINTR) continue; break; }
		if (pfd.revents & (POLLERR | POLLHUP)) break;
		if (pfd.revents & POLLOUT) wl_display_flush(c.display);
		if (pfd.revents & POLLIN) {
			if (wl_display_dispatch(c.display) < 0) break;
		} else if (ret == 0) {
			/* timeout: nudge animation if needed */
			redraw_all(&c);
		}
	}

	lock_client_cleanup(&c);
	return 0;
}
