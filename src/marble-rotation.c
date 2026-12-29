// SPDX-FileCopyrightText: 2026 GhfunNiHe
// SPDX-License-Identifier: LicenseRef-MITNC-1.1
// Rights-Reserved: TDM reserved under EU 2019/790 Art. 4(3), subject to LICENSES/LicenseRef-MITNC-1.1.txt
#define _GNU_SOURCE
#include <errno.h>
#include <glib.h>
#include <stdio.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <systemd/sd-login.h>
#include <unistd.h>

#include "marble-rotation.h"

void marble_rotation_close(struct marble_rotation *rotation)
{
	if (rotation->fd >= 0)
		close(rotation->fd);
	rotation->fd = -1;
	rotation->received = false;
	rotation->transform = 0;
}

bool marble_rotation_connect(struct marble_rotation *rotation, const char *runtime, uid_t uid)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct ucred peer;
	socklen_t size = sizeof(peer);
	int fd;

	marble_rotation_close(rotation);
	if (!runtime || snprintf(address.sun_path, sizeof(address.sun_path),
				 "%s/" MARBLE_ROTATION_SOCKET, runtime) >= (int)sizeof(address.sun_path)) {
		errno = ENAMETOOLONG;
		return false;
	}
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0 || peer.uid != uid) {
		close(fd);
		return false;
	}
	rotation->fd = fd;
	rotation->uid = uid;
	return true;
}

void marble_rotation_check_session(struct marble_rotation *rotation)
{
	char runtime[64];
	uid_t uid;

	/* System clients follow seat changes even if the old desktop stays logged in. */
	rotation->next_check = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
	if (sd_seat_get_active("seat0", NULL, &uid) < 0) {
		marble_rotation_close(rotation);
		return;
	}
	/* Reconnect if the helper never sent the initial orientation. */
	if (rotation->fd >= 0 && rotation->uid == uid && rotation->received)
		return;
	snprintf(runtime, sizeof(runtime), "/run/user/%u", uid);
	marble_rotation_connect(rotation, runtime, uid);
}

bool marble_rotation_read(struct marble_rotation *rotation)
{
	uint8_t turns[32];
	ssize_t count = read(rotation->fd, turns, sizeof(turns));

	if (count < 0 && (errno == EINTR || errno == EAGAIN))
		return true;
	if (count <= 0 || turns[count - 1] > 3) {
		marble_rotation_close(rotation);
		return false;
	}
	rotation->received = true;
	rotation->transform = turns[count - 1];
	return true;
}
