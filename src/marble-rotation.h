// SPDX-FileCopyrightText: 2026 GhfunNiHe
// SPDX-License-Identifier: LicenseRef-MITNC-1.1
// Rights-Reserved: TDM reserved under EU 2019/790 Art. 4(3), subject to LICENSES/LicenseRef-MITNC-1.1.txt
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

/* One byte on connect and on each change, in Wayland quarter turns (0..3). */
#define MARBLE_ROTATION_SOCKET "marble-rotation/transform"

struct marble_rotation {
	int fd;
	uid_t uid;
	bool received;
	uint8_t transform;
	int64_t next_check;
};

/* Start with .fd = -1. A disconnected display defaults to portrait. */
bool marble_rotation_connect(struct marble_rotation *rotation, const char *runtime, uid_t uid);
void marble_rotation_check_session(struct marble_rotation *rotation);
bool marble_rotation_read(struct marble_rotation *rotation);
void marble_rotation_close(struct marble_rotation *rotation);
