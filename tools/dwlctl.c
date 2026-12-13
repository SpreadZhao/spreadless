#define _POSIX_C_SOURCE 200809L
#include <err.h>
#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-client.h>
#include "dwl-control-client.h"
#include "transient-seat-client.h"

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

int
main(int argc, char **argv)
{
	static const struct wl_registry_listener listener = { global, removed };
	int spawn, keyboard, pointer, fd;

	listing = argc == 2 && !strcmp(argv[1], "state");
	spawn = argc >= 3 && !strcmp(argv[1], "spawn");
	keyboard = argc >= 4 && !strcmp(argv[1], "key");
	pointer = argc >= 6 && !strcmp(argv[1], "pointer");
	if (!listing && !spawn && !keyboard && !pointer)
		errx(1, "usage: dwlctl state | spawn PROGRAM [ARGS...] | key ID WTYPE_ARGS... | pointer ID X Y click|scroll [ARGS...]");
	if (keyboard || pointer)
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
	} else if (pointer) {
		fd = target(argv[2], coordinate(argv[3]), coordinate(argv[4]));
		argv[3] = "wlrctl";
		argv[4] = "pointer";
		run(fd, argv + 3, 0);
	}
	wl_display_disconnect(display);
	return 0;
}
