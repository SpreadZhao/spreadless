#define _GNU_SOURCE
#include <err.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>
#include "dwl-control-client.h"
#include "transient-seat-client.h"
#include "virtual-keyboard-client.h"

typedef struct Output {
	struct Output *next;
	char *name;
	uint32_t hidden, count[32];
} Output;

static struct wl_display *display;
static struct wl_registry *registry;
static struct dwl_control_v1 *control;
static struct ext_transient_seat_manager_v1 *manager;
static struct wl_seat *seat;
static Output *outputs;
static const char *target_id;
static int listing, pending, mapped, private_seat;
static uint32_t control_name;

static void
syncdisplay(void)
{
	if (wl_display_roundtrip(display) < 0)
		errx(1, "dwl request failed");
}

static void
output(void *data, struct dwl_control_v1 *ctl, const char *name,
		uint32_t mask, uint32_t visible, uint32_t selected)
{
	Output *o;
	if (target_id)
		return;
	o = calloc(1, sizeof(*o));
	if (!o || !(o->name = strdup(name)))
		err(1, "output");
	o->hidden = mask & ~visible;
	o->next = outputs;
	outputs = o;
	if (listing)
		printf("output %s visible=%u selected=%u\n", name, visible, selected);
}

static void
window(void *data, struct dwl_control_v1 *ctl, const char *id, const char *name,
		uint32_t mask, uint32_t focused, uint32_t x11, uint32_t dedicated)
{
	Output *o;
	int i;
	if (target_id) {
		if (!strcmp(target_id, id)) {
			if (x11)
				errx(1, "XWayland cannot isolate input seats");
			private_seat = dedicated;
		}
		return;
	}
	if (listing)
		printf("window %s output=%s tags=%u focused=%u x11=%u private=%u\n",
				id, name, mask, focused, x11, dedicated);
	for (o = outputs; o; o = o->next)
		if (!strcmp(o->name, name))
			for (i = 0; i < 32; i++)
				if (mask & (1u << i))
					o->count[i]++;
}

static void
launched(void *data, struct dwl_control_v1 *ctl, const char *id)
{
	if (!mapped)
		puts(id);
	mapped = 1;
}

static void
retry(void *data, struct dwl_control_v1 *ctl)
{
	pending = 1;
}

static void
global(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version)
{
	if (!strcmp(iface, dwl_control_v1_interface.name)) {
		control_name = name;
	} else if (!strcmp(iface, ext_transient_seat_manager_v1_interface.name)) {
		manager = wl_registry_bind(reg, name, &ext_transient_seat_manager_v1_interface, 1);
	}
}

static void
snapshot(void)
{
	static const struct dwl_control_v1_listener events = { output, window, launched, retry };
	private_seat = -1;
	control = wl_registry_bind(registry, control_name, &dwl_control_v1_interface, 1);
	dwl_control_v1_add_listener(control, &events, NULL);
	syncdisplay();
	if (target_id && private_seat < 0)
		errx(1, "target no longer available, check the result before repeating input");
}

static void
removed(void *data, struct wl_registry *reg, uint32_t name)
{
}

static void
ready(void *data, struct ext_transient_seat_v1 *handle, uint32_t name)
{
	seat = wl_registry_bind(registry, name, &wl_seat_interface, 1);
}

static void
denied(void *data, struct ext_transient_seat_v1 *handle)
{
	errx(1, "transient seat denied");
}

static void
pair(int fds[2])
{
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) < 0)
		err(1, "socketpair");
}

static int
place(void)
{
	Output *o, *best = NULL;
	uint32_t tag = 0, fewest = UINT_MAX;
	int i, fds[2];

	for (o = outputs; o; o = o->next)
		for (i = 31; i >= 0; i--)
			if ((o->hidden & (1u << i)) && o->count[i] < fewest) {
				best = o;
				tag = 1u << i;
				fewest = o->count[i];
			}
	if (!best)
		errx(1, "no hidden tag available");
	pair(fds);
	dwl_control_v1_place(control, fds[0], best->name, tag);
	close(fds[0]);
	syncdisplay();
	return fds[1];
}

static int
coordinate(const char *s)
{
	char *end;
	long value = strtol(s, &end, 10);
	if (!*s || *end || value < 0 || value > INT_MAX)
		errx(1, "invalid coordinate: %s", s);
	return (int)value;
}

static int
target(const char *id, int x, int y)
{
	static const struct ext_transient_seat_v1_listener events = { ready, denied };
	int fds[2], tries;

	if (!private_seat) {
		if (!manager)
			errx(1, "missing ext-transient-seat-v1");
		ext_transient_seat_v1_add_listener(ext_transient_seat_manager_v1_create(manager), &events, NULL);
		syncdisplay();
		if (!seat)
			errx(1, "no transient seat");
	}
	for (tries = 0; tries < 100; tries++) {
		pair(fds);
		pending = 0;
		dwl_control_v1_target(control, fds[0], seat, id, x, y);
		close(fds[0]);
		syncdisplay();
		if (!pending)
			return fds[1];
		close(fds[1]);
		poll(NULL, 0, 20);
	}
	errx(1, "application did not bind the transient seat");
}

static void
run(int fd, char **cmd, int spawn)
{
	int status, i;
	char number[32];
	struct pollfd pfd = { wl_display_get_fd(display), POLLIN, 0 };
	pid_t pid = fork();

	if (pid < 0)
		err(1, "fork");
	if (!pid) {
		snprintf(number, sizeof(number), "%d", fd);
		if (setenv("WAYLAND_SOCKET", number, 1))
			err(1, "WAYLAND_SOCKET");
		unsetenv("DISPLAY");
		if (spawn) {
			if (setsid() < 0 || !freopen("/dev/null", "r", stdin)
					|| !freopen("/dev/null", "w", stdout)
					|| !freopen("/dev/null", "w", stderr))
				_exit(1);
		} else if (setenv("WAYLAND_DISPLAY", "/dev/null", 1)) {
			err(1, "WAYLAND_DISPLAY");
		}
		execvp(cmd[0], cmd);
		err(1, "%s", cmd[0]);
	}
	close(fd);
	if (!spawn) {
		if (waitpid(pid, &status, 0) < 0 || !WIFEXITED(status) || WEXITSTATUS(status))
			errx(1, "input helper failed");
		snapshot();
		return;
	}
	for (i = 0; i < 300 && !mapped; i++) {
		if (poll(&pfd, 1, 50) > 0 && wl_display_dispatch(display) < 0)
			errx(1, "dwl disconnected");
		if (!mapped && waitpid(pid, &status, WNOHANG) == pid)
			errx(1, "%s exited before mapping a window", cmd[0]);
	}
	if (!mapped)
		errx(1, "no window mapped on the supplied connection within 15 seconds");
}

typedef struct {
	int is_mod;
	int press;
	uint32_t code;
	xkb_mod_mask_t mods;
} KeyOp;

typedef struct {
	struct wl_seat *seat;
	struct zwp_virtual_keyboard_manager_v1 *vk_mgr;
} VkCtx;

static void
vkglobal(void *data, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t version)
{
	VkCtx *ctx = data;
	if (!strcmp(iface, wl_seat_interface.name) && !ctx->seat)
		ctx->seat = wl_registry_bind(reg, name, &wl_seat_interface, 1);
	else if (!strcmp(iface, zwp_virtual_keyboard_manager_v1_interface.name) && !ctx->vk_mgr)
		ctx->vk_mgr = wl_registry_bind(reg, name, &zwp_virtual_keyboard_manager_v1_interface, 1);
}

static uint32_t
nowms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000u);
}

static xkb_mod_mask_t
modmask(struct xkb_keymap *km, const char *name)
{
	const char *xkb = NULL;
	xkb_mod_index_t idx;

	if (!strcasecmp(name, "shift"))
		xkb = XKB_MOD_NAME_SHIFT;
	else if (!strcasecmp(name, "ctrl") || !strcasecmp(name, "control"))
		xkb = XKB_MOD_NAME_CTRL;
	else if (!strcasecmp(name, "alt") || !strcasecmp(name, "mod1"))
		xkb = XKB_MOD_NAME_ALT;
	else if (!strcasecmp(name, "logo") || !strcasecmp(name, "super")
			|| !strcasecmp(name, "win") || !strcasecmp(name, "meta")
			|| !strcasecmp(name, "mod4"))
		xkb = XKB_MOD_NAME_LOGO;
	else if (!strcasecmp(name, "caps") || !strcasecmp(name, "lock"))
		xkb = XKB_MOD_NAME_CAPS;
	else if (!strcasecmp(name, "altgr") || !strcasecmp(name, "mod5"))
		xkb = "Mod5";
	else
		errx(1, "unknown modifier: %s", name);

	idx = xkb_keymap_mod_get_index(km, xkb);
	if (idx == XKB_MOD_INVALID)
		errx(1, "modifier unavailable in keymap: %s", name);
	return (xkb_mod_mask_t)1u << idx;
}

static int
findsym(struct xkb_keymap *km, xkb_keysym_t sym, uint32_t *evdev, xkb_mod_mask_t *mods)
{
	xkb_keycode_t min = xkb_keymap_min_keycode(km);
	xkb_keycode_t max = xkb_keymap_max_keycode(km);
	xkb_mod_mask_t simple = 0;
	xkb_mod_index_t shift = xkb_keymap_mod_get_index(km, XKB_MOD_NAME_SHIFT);
	xkb_mod_index_t mod5 = xkb_keymap_mod_get_index(km, "Mod5");
	int pass, level;

	if (shift != XKB_MOD_INVALID)
		simple |= (xkb_mod_mask_t)1u << shift;
	if (mod5 != XKB_MOD_INVALID)
		simple |= (xkb_mod_mask_t)1u << mod5;

	for (pass = 0; pass < 2; pass++) {
		for (level = 0; level < 4; level++) {
			xkb_keycode_t kc;
			for (kc = min; kc <= max; kc++) {
				const xkb_keysym_t *syms;
				xkb_mod_mask_t masks[16];
				size_t m, i;
				int n;

				if (kc < 8 || (xkb_level_index_t)level >= xkb_keymap_num_levels_for_key(km, kc, 0))
					continue;
				n = xkb_keymap_key_get_syms_by_level(km, kc, 0, level, &syms);
				if (n != 1 || syms[0] != sym)
					continue;
				m = xkb_keymap_key_get_mods_for_level(km, kc, 0, level, masks, 16);
				for (i = 0; i < m; i++) {
					if (pass == 0 && (masks[i] & ~simple))
						continue;
					*evdev = (uint32_t)(kc - 8);
					*mods = masks[i];
					return 1;
				}
			}
		}
	}
	return 0;
}

static void
pushop(KeyOp **ops, size_t *len, size_t *cap, KeyOp op)
{
	if (*len == *cap) {
		*cap = *cap ? *cap * 2 : 32;
		if (!(*ops = realloc(*ops, *cap * sizeof(**ops))))
			err(1, "realloc");
	}
	(*ops)[(*len)++] = op;
}

static uint32_t
nextutf8(const unsigned char **p)
{
	const unsigned char *s = *p;
	uint32_t cp;

	if (s[0] < 0x80) {
		*p += 1;
		return s[0];
	} else if ((s[0] & 0xe0) == 0xc0 && (s[1] & 0xc0) == 0x80) {
		cp = ((uint32_t)(s[0] & 0x1f) << 6) | (s[1] & 0x3f);
		if (cp < 0x80)
			errx(1, "invalid UTF-8");
		*p += 2;
		return cp;
	} else if ((s[0] & 0xf0) == 0xe0 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80) {
		cp = ((uint32_t)(s[0] & 0x0f) << 12) | ((uint32_t)(s[1] & 0x3f) << 6) | (s[2] & 0x3f);
		if (cp < 0x800 || (cp >= 0xd800 && cp <= 0xdfff))
			errx(1, "invalid UTF-8");
		*p += 3;
		return cp;
	} else if ((s[0] & 0xf8) == 0xf0 && (s[1] & 0xc0) == 0x80 && (s[2] & 0xc0) == 0x80
			&& (s[3] & 0xc0) == 0x80) {
		cp = ((uint32_t)(s[0] & 0x07) << 18) | ((uint32_t)(s[1] & 0x3f) << 12)
				| ((uint32_t)(s[2] & 0x3f) << 6) | (s[3] & 0x3f);
		if (cp < 0x10000 || cp > 0x10ffff)
			errx(1, "invalid UTF-8");
		*p += 4;
		return cp;
	}
	errx(1, "invalid UTF-8");
}

static void
sendxkey(int fd, int argc, char **argv)
{
	static const struct wl_registry_listener listener = { vkglobal, removed };
	struct xkb_context *xkb;
	struct xkb_keymap *km;
	struct wl_display *dpy;
	struct wl_registry *reg;
	struct zwp_virtual_keyboard_v1 *vk;
	VkCtx ctx = { 0 };
	KeyOp *ops = NULL;
	size_t len = 0, cap = 0, i, kmlen;
	char *kmstr;
	int kmfd, literal = 0;
	xkb_mod_mask_t held = 0, cur = 0;
	ssize_t written;

	if (!(xkb = xkb_context_new(XKB_CONTEXT_NO_FLAGS)))
		errx(1, "xkb_context_new failed");
	if (!(km = xkb_keymap_new_from_names(xkb, NULL, XKB_KEYMAP_COMPILE_NO_FLAGS)))
		errx(1, "xkb_keymap_new_from_names failed");

	for (i = 0; (int)i < argc; i++) {
		const char *arg = argv[i];
		if (!literal && !strcmp(arg, "--")) {
			literal = 1;
			continue;
		}
		if (!literal && (!strcmp(arg, "-M") || !strcmp(arg, "-m"))) {
			if ((int)i + 1 >= argc)
				errx(1, "missing argument to %s", arg);
			pushop(&ops, &len, &cap, (KeyOp){
				.is_mod = 1,
				.press = arg[1] == 'M',
				.mods = modmask(km, argv[++i]),
			});
			continue;
		}
		if (!literal && !strcmp(arg, "-k")) {
			xkb_keysym_t sym;
			uint32_t evdev;
			xkb_mod_mask_t mods;
			if ((int)i + 1 >= argc)
				errx(1, "missing argument to -k");
			arg = argv[++i];
			sym = xkb_keysym_from_name(arg, XKB_KEYSYM_NO_FLAGS);
			if (sym == XKB_KEY_NoSymbol)
				sym = xkb_keysym_from_name(arg, XKB_KEYSYM_CASE_INSENSITIVE);
			if (sym == XKB_KEY_NoSymbol || !findsym(km, sym, &evdev, &mods))
				errx(1, "key not in standard keymap: %s", arg);
			pushop(&ops, &len, &cap, (KeyOp){ .code = evdev, .mods = mods });
			continue;
		}
		if (!literal && arg[0] == '-' && arg[1])
			errx(1, "unknown option: %s", arg);
		{
			const unsigned char *p = (const unsigned char *)arg;
			while (*p) {
				uint32_t cp = nextutf8(&p);
				xkb_keysym_t sym = cp == '\n' ? XKB_KEY_Return
						: cp == '\t' ? XKB_KEY_Tab
						: xkb_utf32_to_keysym(cp);
				uint32_t evdev;
				xkb_mod_mask_t mods;
				if (sym == XKB_KEY_NoSymbol || !findsym(km, sym, &evdev, &mods))
					errx(1, "character not in standard keymap: U+%04X", cp);
				pushop(&ops, &len, &cap, (KeyOp){ .code = evdev, .mods = mods });
			}
		}
	}

	if (!(kmstr = xkb_keymap_get_as_string(km, XKB_KEYMAP_FORMAT_TEXT_V1)))
		errx(1, "xkb_keymap_get_as_string failed");
	kmlen = strlen(kmstr) + 1;
	if ((kmfd = memfd_create("dwlctl-keymap", MFD_CLOEXEC)) < 0)
		err(1, "memfd_create");
	written = write(kmfd, kmstr, kmlen);
	if (written < 0)
		err(1, "write keymap");
	if ((size_t)written != kmlen)
		errx(1, "short write to keymap");
	free(kmstr);

	if (!(dpy = wl_display_connect_to_fd(fd)))
		err(1, "helper Wayland");
	reg = wl_display_get_registry(dpy);
	wl_registry_add_listener(reg, &listener, &ctx);
	if (wl_display_roundtrip(dpy) < 0 || !ctx.seat || !ctx.vk_mgr)
		errx(1, "missing virtual keyboard or seat on helper connection");
	vk = zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(ctx.vk_mgr, ctx.seat);
	zwp_virtual_keyboard_v1_keymap(vk, WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, kmfd, (uint32_t)kmlen);
	close(kmfd);
	if (wl_display_roundtrip(dpy) < 0)
		errx(1, "virtual keyboard keymap failed");

	for (i = 0; i < len; i++) {
		if (ops[i].is_mod) {
			if (ops[i].press)
				held |= ops[i].mods;
			else
				held &= ~ops[i].mods;
			if (held != cur) {
				zwp_virtual_keyboard_v1_modifiers(vk, held, 0, 0, 0);
				cur = held;
			}
		} else {
			xkb_mod_mask_t want = held | ops[i].mods;
			if (want != cur) {
				zwp_virtual_keyboard_v1_modifiers(vk, want, 0, 0, 0);
				cur = want;
			}
			zwp_virtual_keyboard_v1_key(vk, nowms(), ops[i].code, WL_KEYBOARD_KEY_STATE_PRESSED);
			zwp_virtual_keyboard_v1_key(vk, nowms(), ops[i].code, WL_KEYBOARD_KEY_STATE_RELEASED);
			if (held != cur) {
				zwp_virtual_keyboard_v1_modifiers(vk, held, 0, 0, 0);
				cur = held;
			}
		}
	}
	if (cur)
		zwp_virtual_keyboard_v1_modifiers(vk, 0, 0, 0, 0);
	if (wl_display_roundtrip(dpy) < 0)
		errx(1, "virtual keyboard input failed");

	zwp_virtual_keyboard_v1_destroy(vk);
	zwp_virtual_keyboard_manager_v1_destroy(ctx.vk_mgr);
	wl_seat_destroy(ctx.seat);
	wl_registry_destroy(reg);
	wl_display_disconnect(dpy);
	xkb_keymap_unref(km);
	xkb_context_unref(xkb);
	free(ops);
	snapshot();
}

int
main(int argc, char **argv)
{
	static const struct wl_registry_listener listener = { global, removed };
	int spawn, keyboard, xkey, pointer, fd;

	listing = argc == 2 && !strcmp(argv[1], "state");
	spawn = argc >= 3 && !strcmp(argv[1], "spawn");
	keyboard = argc >= 4 && !strcmp(argv[1], "key");
	xkey = argc >= 4 && !strcmp(argv[1], "xkey");
	pointer = argc >= 6 && !strcmp(argv[1], "pointer");
	if (!listing && !spawn && !keyboard && !xkey && !pointer)
		errx(1, "usage: dwlctl state | spawn PROGRAM [ARGS...] | key ID WTYPE_ARGS... | xkey ID [-M MOD] [-m MOD] [-k KEY]... [-- TEXT...] | pointer ID X Y click|scroll [ARGS...]");
	if (keyboard || xkey || pointer)
		target_id = argv[2];
	if (!(display = wl_display_connect(NULL)))
		err(1, "Wayland");
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &listener, NULL);
	syncdisplay();
	if (!control_name)
		errx(1, "missing dwl-control-v1");
	snapshot();
	if (spawn) {
		run(place(), argv + 2, 1);
	} else if (keyboard) {
		fd = target(argv[2], -1, -1);
		argv[2] = "wtype";
		run(fd, argv + 2, 0);
	} else if (xkey) {
		fd = target(argv[2], -1, -1);
		sendxkey(fd, argc - 3, argv + 3);
	} else if (pointer) {
		fd = target(argv[2], coordinate(argv[3]), coordinate(argv[4]));
		argv[3] = "wlrctl";
		argv[4] = "pointer";
		run(fd, argv + 3, 0);
	}
	wl_display_disconnect(display);
	return 0;
}
