/* SPDX-License-Identifier: MIT */
#define _GNU_SOURCE

#include <errno.h>
#include <glob.h>
#include <glib.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "marble-camera.h"

struct worker {
	const char *device;
	const char *sensor;
	pid_t pid;
};

static struct worker workers[] = {
	{ "/dev/video40", "imx355", 0 },
	{ "/dev/video41", "s5k3p9", 0 },
	{ "/dev/video42", "gc02m1", 0 },
	{ "/dev/video43", "ov64b40", 0 },
};

char *marble_camera_sensor_path(const char *device)
{
	char path[128];
	glob_t matches = { 0 };
	char *node = NULL;

	for (size_t i = 0; i < G_N_ELEMENTS(workers); i++) {
		if (strcmp(device, workers[i].device))
			continue;
		snprintf(path, sizeof(path), "/sys/bus/i2c/drivers/%s/*/video4linux/v4l-subdev*",
			 workers[i].sensor);
		if (glob(path, 0, NULL, &matches) == 0)
			node = g_strconcat("/dev", strrchr(matches.gl_pathv[0], '/'), NULL);
		break;
	}
	globfree(&matches);
	return node;
}

static void start_worker(struct worker *worker, const sigset_t *mask)
{
	/* Keep exclusive-caps devices output-only until their sensor registers. */
	g_autofree char *sensor = marble_camera_sensor_path(worker->device);
	if (access(worker->device, F_OK) < 0 || !sensor)
		return;

	pid_t child = fork();
	if (child < 0) {
		perror("Fork camera worker");
		return;
	}
	if (!child) {
		sigprocmask(SIG_SETMASK, mask, NULL);
		execl("/proc/self/exe", "marble-camera", worker->device, NULL);
		perror("Start camera worker");
		_exit(127);
	}
	worker->pid = child;
}

static int run_manager(void)
{
	const struct timespec retry = { .tv_sec = 2 };
	const size_t count = sizeof(workers) / sizeof(workers[0]);
	sigset_t signals, original;
	int result = 0;
	bool start = true;

	sigemptyset(&signals);
	sigaddset(&signals, SIGINT);
	sigaddset(&signals, SIGTERM);
	sigaddset(&signals, SIGCHLD);
	if (sigprocmask(SIG_BLOCK, &signals, &original) < 0) {
		perror("Block camera supervisor signals");
		return 1;
	}

	for (;;) {
		bool missing = false;
		for (size_t i = 0; i < count; i++) {
			struct worker *worker = &workers[i];
			if (worker->pid && waitpid(worker->pid, NULL, WNOHANG) == worker->pid) {
				fprintf(stderr, "%s worker exited, retrying in 2 seconds\n", worker->device);
				worker->pid = 0;
			} else if (!worker->pid && start) {
				start_worker(worker, &original);
			}
			if (!worker->pid)
				missing = true;
		}

		/* Sleep until a child exits. Only missing workers need a retry timer. */
		int sig = sigtimedwait(&signals, NULL, missing ? &retry : NULL);
		if (sig == SIGTERM || sig == SIGINT)
			break;
		start = sig < 0 && errno == EAGAIN;
		if (sig < 0 && !start && errno != EINTR) {
			perror("Wait for camera workers");
			result = 1;
			break;
		}
	}

	for (size_t i = 0; i < count; i++)
		if (workers[i].pid)
			kill(workers[i].pid, SIGTERM);
	while (waitpid(-1, NULL, 0) > 0 || errno == EINTR)
		;
	return result;
}

int main(int argc, char **argv)
{
	const char *name = strrchr(argv[0], '/');
	name = name ? name + 1 : argv[0];
	if (!strcmp(name, "marble-camera-rotation"))
		return marble_camera_rotation_main();
	if (!strcmp(name, "marble-camera-manager"))
		return run_manager();
	return marble_camera_main(argc, argv);
}
