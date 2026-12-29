// SPDX-FileCopyrightText: 2026 GhfunNiHe
// SPDX-License-Identifier: LicenseRef-MITNC-1.1
// Rights-Reserved: TDM reserved under EU 2019/790 Art. 4(3), subject to LICENSES/LicenseRef-MITNC-1.1.txt
#define _GNU_SOURCE
/* Report the built-in display's transform to local subscribers. */
#include <errno.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <systemd/sd-daemon.h>
#include <unistd.h>
#include <wayland-client.h>

#include "marble-rotation.h"

#define UNUSED __attribute__((unused))

struct output {
	struct wl_list link;
	struct wl_output *proxy;
	uint32_t id;
	bool internal;
	int transform;
};

static struct wl_list outputs;

#define MAX_CLIENTS 8

static int listener_fd = -1;
static int clients[MAX_CLIENTS];

static void close_client(unsigned int index)
{
	close(clients[index]);
	clients[index] = -1;
}

static void broadcast(uint8_t transform)
{
	for (unsigned int i = 0; i < MAX_CLIENTS; i++) {
		if (clients[i] < 0)
			continue;
		if (send(clients[i], &transform, 1, MSG_NOSIGNAL) != 1)
			close_client(i);
	}
}

static int open_socket(const char *runtime)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };

	/* The user unit owns the socket directory and removes it on stop. */
	if (!marble_rotation_path(address.sun_path, sizeof(address.sun_path), runtime))
		return -1;
	listener_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (listener_fd < 0 || bind(listener_fd, (struct sockaddr *)&address, sizeof(address)) < 0)
		return -1;
	return listen(listener_fd, MAX_CLIENTS);
}

static void accept_clients(uint8_t transform)
{
	for (;;) {
		int fd = accept4(listener_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
		if (fd < 0)
			return;
		unsigned int slot;
		for (slot = 0; slot < MAX_CLIENTS && clients[slot] >= 0; slot++)
			;
		if (slot == MAX_CLIENTS) {
			close(fd);
			continue;
		}
		clients[slot] = fd;
		if (send(fd, &transform, 1, MSG_NOSIGNAL) != 1)
			close_client(slot);
	}
}

static void geometry(void *data, struct wl_output *proxy UNUSED,
		     int32_t x UNUSED, int32_t y UNUSED, int32_t width UNUSED,
		     int32_t height UNUSED, int32_t subpixel UNUSED,
		     const char *make UNUSED, const char *model UNUSED, int32_t transform)
{
	struct output *output = data;

	/* Publish only rotation, ignoring display reflections. */
	if (transform >= WL_OUTPUT_TRANSFORM_NORMAL && transform <= WL_OUTPUT_TRANSFORM_FLIPPED_270)
		output->transform = transform & 3;
}

static void name(void *data, struct wl_output *proxy UNUSED, const char *name)
{
	struct output *output = data;
	output->internal = !strncmp(name, "DSI-", 4);
}

static void mode(void *data UNUSED, struct wl_output *proxy UNUSED, uint32_t flags UNUSED,
		 int32_t width UNUSED, int32_t height UNUSED, int32_t refresh UNUSED)
{
}

static void done(void *data UNUSED, struct wl_output *proxy UNUSED)
{
}

static void scale(void *data UNUSED, struct wl_output *proxy UNUSED, int32_t factor UNUSED)
{
}

static void description(void *data UNUSED, struct wl_output *proxy UNUSED, const char *text UNUSED)
{
}

static const struct wl_output_listener output_listener = {
	.geometry = geometry,
	.mode = mode,
	.done = done,
	.scale = scale,
	.name = name,
	.description = description,
};

static void add_output(void *data UNUSED, struct wl_registry *registry, uint32_t id,
		       const char *interface, uint32_t version)
{
	struct output *output;

	if (strcmp(interface, wl_output_interface.name))
		return;
	output = calloc(1, sizeof(*output));
	if (!output)
		return;
	output->id = id;
	output->proxy = wl_registry_bind(registry, id, &wl_output_interface, version < 4 ? version : 4);
	if (!output->proxy) {
		free(output);
		return;
	}
	wl_output_add_listener(output->proxy, &output_listener, output);
	wl_list_insert(&outputs, &output->link);
}

static void remove_output(void *data UNUSED, struct wl_registry *registry UNUSED, uint32_t id)
{
	struct output *output;

	wl_list_for_each(output, &outputs, link) {
		if (output->id == id) {
			wl_list_remove(&output->link);
			wl_output_destroy(output->proxy);
			free(output);
			return;
		}
	}
}

static const struct wl_registry_listener registry_listener = {
	.global = add_output,
	.global_remove = remove_output,
};

static uint8_t screen_transform(void)
{
	struct output *output;
	bool single = wl_list_length(&outputs) == 1;

	wl_list_for_each(output, &outputs, link) {
		if (output->internal || single)
			return output->transform;
	}
	return WL_OUTPUT_TRANSFORM_NORMAL;
}

static int watch(struct wl_display *display)
{
	struct pollfd fds[2 + MAX_CLIENTS];
	int previous = -1;

	/* First enumerate globals, then collect the initial geometry and names. */
	if (wl_display_roundtrip(display) < 0 || wl_display_roundtrip(display) < 0)
		return 1;
	alarm(0);
	sd_notify(0, "READY=1");
	for (;;) {
		uint8_t transform = screen_transform();
		if (transform != previous) {
			broadcast(transform);
			previous = transform;
		}
		memset(fds, 0, sizeof(fds));
		fds[0].fd = wl_display_get_fd(display);
		fds[0].events = POLLIN;
		fds[1].fd = listener_fd;
		fds[1].events = POLLIN;
		for (unsigned int i = 0; i < MAX_CLIENTS; i++) {
			fds[2 + i].fd = clients[i];
			fds[2 + i].events = POLLIN;
		}
		if (wl_display_flush(display) < 0) {
			if (errno != EAGAIN)
				return 1;
			fds[0].events |= POLLOUT;
		}
		if (poll(fds, 2 + MAX_CLIENTS, -1) < 0) {
			if (errno == EINTR)
				continue;
			return 1;
		}
		for (unsigned int i = 0; i < MAX_CLIENTS; i++)
			if (clients[i] >= 0 && fds[2 + i].revents)
				close_client(i);
		if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL))
			return 0;
		if ((fds[0].revents & POLLIN) && wl_display_dispatch(display) < 0)
			return 1;
		if (fds[1].revents & POLLIN)
			accept_clients(screen_transform());
	}
}

int main(void)
{
	const char *runtime = getenv("XDG_RUNTIME_DIR");
	struct wl_display *display;
	struct wl_registry *registry;
	struct output *output, *next;
	int result;

	for (unsigned int i = 0; i < MAX_CLIENTS; i++)
		clients[i] = -1;

	/* Bound setup even when a compositor accepts connections but stalls. */
	alarm(2);
	display = wl_display_connect(NULL);
	if (!display) {
		perror("Connect to Wayland display");
		return 1;
	}
	if (open_socket(runtime) < 0) {
		if (!runtime || !*runtime)
			fprintf(stderr, "Set XDG_RUNTIME_DIR before starting display rotation\n");
		else
			perror("Create display rotation socket");
		wl_display_disconnect(display);
		return 1;
	}
	wl_list_init(&outputs);
	registry = wl_display_get_registry(display);
	wl_registry_add_listener(registry, &registry_listener, NULL);
	result = watch(display);
	wl_list_for_each_safe(output, next, &outputs, link)
		remove_output(NULL, registry, output->id);
	wl_registry_destroy(registry);
	wl_display_disconnect(display);
	close(listener_fd);
	return result;
}
