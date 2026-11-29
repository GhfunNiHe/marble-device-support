/* SPDX-License-Identifier: MIT */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <linux/tee.h>
#include <signal.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <unistd.h>
#include "MinkCom.h"
#include "marble_sensor.h"

static int acquired(const char *operation, int32_t status, Object value)
{
	printf("%s status=%" PRId32 " object=%s\n", operation, status,
	       Object_isNull(value) ? "null" : "present");
	return status == 0 && !Object_isNull(value);
}

static int check_qtee(void)
{
	struct tee_ioctl_version_data version = { 0 };
	int fd = open("/dev/tee0", O_RDWR | O_CLOEXEC);
	if (fd < 0)
		return -errno;
	int rc = ioctl(fd, TEE_IOC_VERSION, &version);
	rc = rc < 0				 ? -errno :
	     version.impl_id == TEE_IMPL_ID_QTEE ? 0 :
						   -ENODEV;
	close(fd);
	return rc;
}

static int run(const char *firmware_dir, enum marble_mode mode,
	       struct marble_control *control)
{
	Object root = Object_NULL, env = Object_NULL;
	Object loader = Object_NULL, app = Object_NULL;
	uint32_t arch = 0;
	int32_t status;
	int dir = -1;
	int rc = check_qtee();
	if (rc)
		return rc;
	if (mode != LOAD_ONLY) {
		dir = open("/sys/bus/platform/devices/fingerprint-fpc",
			   O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (dir < 0)
			return -errno;
		if (flock(dir, LOCK_EX | LOCK_NB) < 0) {
			rc = errno == EWOULDBLOCK ? -EBUSY : -errno;
			perror("claim fingerprint diagnostic");
			goto done;
		}
	}
	rc = -EIO;
	status = MinkCom_getRootEnvObject(&root);
	if (!acquired("getRootEnvObject", status, root))
		goto done;
	status = MinkCom_getClientEnvObject(root, &env);
	if (!acquired("getClientEnvObject", status, env))
		goto done;
	status = fpc_client_env_open(env, 122, &loader);
	if (!acquired("IClientEnv_open(122)", status, loader))
		goto done;
	status = fpc_qsee_lookup(loader, "fpcmar", 6, &app, &arch);
	if (!acquired("lookupTA(fpcmar)", status, app)) {
		/* Only APP_NOT_LOADED permits loading the signed image. */
		if (status != 23 || !Object_isNull(app))
			goto done;
		status = marble_load_fpc(loader, firmware_dir, &app);
		if (!acquired("signed fpcmar load", status, app)) {
			if (status < 0)
				rc = status;
			goto done;
		}
		/* The loader verifies ELFCLASS64 and EM_AARCH64. */
		arch = ELFCLASS64;
	} else if (mode != LOAD_ONLY) {
		rc = -EBUSY;
		goto done;
	}
	printf("Signed fpcmar application handle acquired; ELF class=%" PRIu32
	       "\n",
	       arch);
	rc = mode == LOAD_ONLY ?
		     0 :
		     marble_test_sensor(root, app, arch, dir, mode, control);
done:
	Object_RELEASE_IF(app);
	Object_RELEASE_IF(loader);
	Object_RELEASE_IF(env);
	Object_RELEASE_IF(root);
	if (dir >= 0)
		close(dir);
	return rc;
}

int main(int argc, char **argv)
{
	enum marble_mode mode;
	struct marble_control control = { .signal_fd = -1 };
	if (argc == 3 && !strcmp(argv[1], "--session"))
		mode = CLAIM_SESSION;
	else if (argc == 3 && !strcmp(argv[1], "--load-only"))
		mode = LOAD_ONLY;
	else if (argc == 3 && !strcmp(argv[1], "--check-enrollment-challenge"))
		mode = CHECK_CHALLENGE;
	else if (argc == 3 && !strcmp(argv[1], "--touch"))
		mode = TEST_TOUCH;
	else {
		fprintf(stderr,
			"Usage: %s {--session|--load-only|--touch|--check-enrollment-challenge} FIRMWARE_DIR\n",
			argv[0]);
		return 2;
	}
	if (mode == CLAIM_SESSION) {
		int p = fcntl(STDOUT_FILENO, F_DUPFD_CLOEXEC, 3);
		if (p < 0 || dup2(STDERR_FILENO, STDOUT_FILENO) < 0 ||
		    !(control.protocol = fdopen(p, "w")))
			return 1;
		setvbuf(control.protocol, NULL, _IONBF, 0);
		signal(SIGPIPE, SIG_IGN);
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	sigset_t blocked;
	sigemptyset(&blocked);
	sigaddset(&blocked, SIGHUP);
	sigaddset(&blocked, SIGINT);
	sigaddset(&blocked, SIGTERM);
	/* Block before MINK starts its worker threads. The polling thread alone
	 * handles termination and can power the sensor down on every exit. */
	int rc = -EIO;
	if (sigprocmask(SIG_BLOCK, &blocked, NULL) == 0) {
		control.signal_fd =
			signalfd(-1, &blocked, SFD_CLOEXEC | SFD_NONBLOCK);
		if (control.signal_fd >= 0)
			rc = run(argv[2], mode, &control);
	}
	if (control.signal_fd >= 0)
		close(control.signal_fd);
	if (rc)
		fprintf(stderr, "FPC sensor: %s (%d)\n", strerror(-rc), rc);
	if (control.protocol) {
		/* The terminal reply follows power-down, TA release, and unlock. */
		if (rc)
			fprintf(control.protocol, "ERROR %d\n", -rc);
		else
			fputs("OK\n", control.protocol);
		fclose(control.protocol);
	}
	return rc ? 1 : 0;
}
