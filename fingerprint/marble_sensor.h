/* SPDX-License-Identifier: MIT */
#pragma once

#include <stdio.h>
#include "fpc_qtee_compat.h"

enum marble_mode { LOAD_ONLY, CHECK_CHALLENGE, TEST_TOUCH, CLAIM_SESSION };

struct marble_control {
	FILE *protocol;
	int signal_fd;
	char input[16];
	size_t used;
};

int marble_load_fpc(Object loader, const char *directory, Object *app);
int marble_test_sensor(Object root, Object app, uint32_t arch, int dir,
		       enum marble_mode mode, struct marble_control *control);
