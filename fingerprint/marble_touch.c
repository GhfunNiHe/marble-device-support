/* SPDX-License-Identifier: MIT */
#include <ctype.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "MinkCom.h"
#include "marble_sensor.h"

/* FPC route and response layout verified in marble's stock FPC HAL. */
enum sensor_op {
	SENSOR_INIT = 0,
	SENSOR_CHECK_LOST = 1,
	SENSOR_WAIT_UP = 2,
	SENSOR_WAIT_DOWN = 3,
	SENSOR_SLEEP = 5,
	SENSOR_OTP_INFO = 6,
	SENSOR_QUALIFY = 11
};
enum { SHARED_BYTES = 4096, MESSAGE_BYTES = 64, TOUCH_TIMEOUT_MS = 240000 };

struct sensor {
	Object app;
	Object region;
	void *shared;
	uint32_t app_arch;
};

static int transfer(struct sensor *s, uint32_t route, uint32_t operation,
		    int32_t *reply)
{
	const uint32_t size = SHARED_BYTES, offset = 4;
	uint8_t request[MESSAGE_BYTES] = { 0 }, response[MESSAGE_BYTES] = { 0 };
	size_t returned_request = 0, returned_response = 0;

	memcpy(request, &size, sizeof(size));
	int rc = fpc_qsee_send_request(s->app, request, sizeof(request),
				       response, sizeof(response), request,
				       sizeof(request), &returned_request,
				       response, sizeof(response),
				       &returned_response, &offset, 1,
				       s->app_arch == ELFCLASS64, s->region,
				       Object_NULL, Object_NULL, Object_NULL);
	printf("command(%" PRIu32 ",%" PRIu32
	       ") transport=%d response_bytes=%zu",
	       route, operation, rc, returned_response);
	if (rc || returned_response < sizeof(*reply)) {
		puts("");
		return rc ? -EREMOTEIO : -EBADMSG;
	}
	memcpy(reply, response, sizeof(*reply));
	printf(" ta_status=%" PRId32 "\n", *reply);
	return 0;
}

static void prepare_command(struct sensor *s, uint32_t route,
			    uint32_t operation)
{
	memset(s->shared, 0, SHARED_BYTES);
	memcpy(s->shared, &route, sizeof(route));
	memcpy((uint8_t *)s->shared + 4, &operation, sizeof(operation));
}

static int sensor_command(struct sensor *s, enum sensor_op op, int32_t *reply)
{
	prepare_command(s, 10, op);
	return transfer(s, 10, op, reply);
}

static int check_build_info(struct sensor *s)
{
	const uint32_t length = 1024;
	int32_t status;
	prepare_command(s, 12, 1);
	memcpy((uint8_t *)s->shared + 20, &length, sizeof(length));
	int rc = transfer(s, 12, 1, &status);
	if (rc || status)
		return rc ? rc : -EREMOTEIO;
	const char *version = (const char *)s->shared + 24;
	size_t len = strnlen(version, length);
	printf("TA build information length=%zu\n", len);
	return len && len < length ? 0 : -EBADMSG;
}

static int get_enrollment_challenge(struct sensor *s, uint64_t *challenge)
{
	int32_t status;
	/* Stock pre_enroll and post_enroll both use route 3, operation 2. */
	prepare_command(s, 3, 2);
	int rc = transfer(s, 3, 2, &status);
	if (rc || status)
		return rc ? rc : -EREMOTEIO;
	memcpy(challenge, (uint8_t *)s->shared + 8, sizeof(*challenge));
	return 0;
}

static int check_enrollment_challenge(struct sensor *s)
{
	uint64_t first = 0, second = 0;
	int rc = get_enrollment_challenge(s, &first);
	if (!rc)
		rc = get_enrollment_challenge(s, &second);
	if (!rc && (!first || !second || first == second))
		rc = -EBADMSG;
	explicit_bzero(s->shared, SHARED_BYTES);
	explicit_bzero(&first, sizeof(first));
	explicit_bzero(&second, sizeof(second));
	if (rc)
		fprintf(stderr,
			"Enrollment challenge rotation could not be verified (status %d)\n",
			rc);
	else
		puts("CHALLENGE_CONFIRMED two successful requests returned distinct nonzero challenges");
	return rc;
}

static int run_zero_status(struct sensor *s, enum sensor_op op)
{
	int32_t reply;
	int rc = sensor_command(s, op, &reply);
	return rc ? rc : (reply ? -EREMOTEIO : 0);
}

static int sysfs_write(int dir, const char *name, const char *value)
{
	int fd = openat(dir, name, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		perror(name);
		return -errno;
	}
	size_t length = strlen(value);
	ssize_t n = write(fd, value, length);
	int rc = n == (ssize_t)length ? 0 : n < 0 ? -errno : -EIO;
	if (n < 0)
		perror(name);
	close(fd);
	printf("%s=%s result=%s\n", name, value,
	       n == (ssize_t)length ? "ok" : "error");
	return rc;
}

static int read_level(int fd, int *level)
{
	char data[8];
	if (lseek(fd, 0, SEEK_SET) < 0)
		return -1;
	ssize_t n = read(fd, data, sizeof(data) - 1);
	if (n <= 0)
		return -1;
	data[n] = '\0';
	if (sscanf(data, "%d", level) != 1 || *level < -1 || *level > 1)
		return -1;
	return 0;
}

static int read_count(uint64_t *count)
{
	FILE *fp = fopen("/proc/interrupts", "re");
	if (!fp)
		return -1;
	char *line = NULL;
	size_t size = 0;
	int rc = -1;
	while (getline(&line, &size, fp) >= 0) {
		if (!strstr(line, " fingerprint-fpc\n"))
			continue;
		char *p = strchr(line, ':');
		if (!p)
			break;
		++p;
		uint64_t total = 0;
		unsigned int fields = 0;
		while (true) {
			while (isspace((unsigned char)*p))
				++p;
			if (!isdigit((unsigned char)*p))
				break;
			total += strtoull(p, &p, 10);
			++fields;
		}
		if (fields) {
			*count = total;
			rc = 0;
		}
		break;
	}
	free(line);
	fclose(fp);
	return rc;
}

static int64_t monotonic_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

enum event {
	IRQ_EVENT,
	WAIT_COMMAND,
	WATCH_COMMAND,
	CANCEL_COMMAND,
	CLOSE_COMMAND
};

static int next_event(struct marble_control *c, int irq, int timeout_ms)
{
	struct pollfd fds[] = { { .fd = c->signal_fd, .events = POLLIN },
				{ .fd = c->protocol ? STDIN_FILENO : -1,
				  .events = POLLIN },
				{ .fd = irq, .events = POLLPRI | POLLERR } };
	int64_t deadline = timeout_ms < 0 ? 0 : monotonic_ms() + timeout_ms;
	for (;;) {
		int ms = -1;
		if (timeout_ms >= 0) {
			int64_t remaining = deadline - monotonic_ms();
			if (remaining <= 0)
				return -ETIMEDOUT;
			ms = remaining;
		}
		int n = poll(fds, sizeof(fds) / sizeof(fds[0]), ms);
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return -errno;
		if (n == 0)
			return -ETIMEDOUT;
		if (fds[0].revents)
			return -EINTR;
		if (fds[1].revents) {
			char ch;
			ssize_t bytes = read(STDIN_FILENO, &ch, 1);
			if (bytes < 0 && errno == EINTR)
				continue;
			if (bytes < 0)
				return -errno;
			if (bytes == 0)
				return CLOSE_COMMAND;
			if (ch == '\n') {
				c->input[c->used] = 0;
				c->used = 0;
				if (!strcmp(c->input, "CLOSE"))
					return CLOSE_COMMAND;
				if (!strcmp(c->input, "WATCH"))
					return WATCH_COMMAND;
				if (!strcmp(c->input, "WAIT"))
					return WAIT_COMMAND;
				if (!strcmp(c->input, "CANCEL"))
					return CANCEL_COMMAND;
				return -EPROTO;
			}
			if (!ch || c->used == sizeof(c->input) - 1)
				return -EPROTO;
			c->input[c->used++] = ch;
		} else if (fds[2].revents & (POLLNVAL | POLLHUP)) {
			return -ENODEV;
		} else if (fds[2].revents) {
			return IRQ_EVENT;
		}
	}
}

static int notify(struct marble_control *c, const char *event)
{
	if (c->protocol && fprintf(c->protocol, "%s\n", event) < 0)
		return -EPIPE;
	return 0;
}

/* The stock HAL's fpc_check_hwid reads the first 16 bits of the OTP
 * information. Keep only the model byte; the rest is factory data. */
static int check_hardware_id(struct sensor *s)
{
	uint16_t hwid = 0;
	int32_t status;
	int rc = sensor_command(s, SENSOR_OTP_INFO, &status);
	if (!rc && !status)
		memcpy(&hwid, (uint8_t *)s->shared + 8, sizeof(hwid));
	explicit_bzero(s->shared, SHARED_BYTES);
	if (rc || status)
		return rc ? rc : -ENODEV;
	printf("FPC sensor model byte=0x%02x\n", hwid >> 8);
	/* Marble FPC model. The low byte varies by factory and revision. */
	return (hwid >> 8) == 0x18 ? 0 : -ENODEV;
}

static int qualify_irq(struct sensor *s, enum sensor_op op)
{
	int32_t qualified;
	int rc = sensor_command(s, SENSOR_QUALIFY, &qualified);
	/* For lift-off the stock HAL first qualifies the IRQ and then asks
	 * the sensor if the finger really left. Only a positive reply counts. */
	if (!rc && qualified > 0 && op == SENSOR_WAIT_UP)
		rc = sensor_command(s, SENSOR_CHECK_LOST, &qualified);
	if (rc || qualified < 0)
		return rc ? rc : -EREMOTEIO;
	return qualified > 0;
}

static int wait_transition(struct sensor *s, struct marble_control *c, int irq,
			   uint64_t baseline, enum sensor_op op,
			   int64_t deadline)
{
	for (;;) {
		uint64_t count;
		int level;
		if (read_level(irq, &level) || read_count(&count))
			return -EIO;
		if (count > baseline && level == 1) {
			int rc = qualify_irq(s, op);
			if (rc)
				return rc < 0 ? rc : 0;
			if (read_count(&baseline))
				return -EIO;
			rc = run_zero_status(s, op);
			if (rc)
				return rc;
		}
		int timeout = -1;
		if (deadline) {
			int64_t remaining = deadline - monotonic_ms();
			if (remaining <= 0)
				return -ETIMEDOUT;
			timeout = (int)remaining;
		}
		int event = next_event(c, irq, timeout);
		switch (event) {
		case IRQ_EVENT:
			break;
		case CLOSE_COMMAND:
			return -ESHUTDOWN;
		case CANCEL_COMMAND:
			return -ECANCELED;
		default:
			return event < 0 ? event : -EPROTO;
		}
	}
}

static int monitor_sensor(struct sensor *s, struct marble_control *c, int dir,
			  int irq, bool watch)
{
	enum sensor_op op = SENSOR_WAIT_DOWN;
	bool first = true;
	int rc;
	do {
		uint64_t baseline;
		if (read_count(&baseline))
			return -EIO;
		rc = run_zero_status(s, op);
		if (rc)
			break;
		if (op == SENSOR_WAIT_DOWN) {
			rc = sysfs_write(dir, "fingerdown_wait", "enable");
			if (rc)
				break;
		}
		if (first) {
			rc = notify(c, "ARMED");
			puts("TOUCH_READY");
			first = false;
		}
		if (!rc)
			rc = wait_transition(
				s, c, irq, baseline, op,
				watch ? 0 : monotonic_ms() + TOUCH_TIMEOUT_MS);
		if (op == SENSOR_WAIT_DOWN) {
			int stop =
				sysfs_write(dir, "fingerdown_wait", "disable");
			if (stop)
				rc = stop;
		}
		if (!rc && watch) {
			rc = notify(c, op == SENSOR_WAIT_DOWN ? "PRESENT" :
								"ABSENT");
			op = op == SENSOR_WAIT_DOWN ? SENSOR_WAIT_UP :
						      SENSOR_WAIT_DOWN;
		}
	} while (!rc && watch);
	int sleep = run_zero_status(s, SENSOR_SLEEP);
	if (sleep)
		return sleep;
	if (!rc)
		puts("TOUCH_CONFIRMED fresh IRQ and positive TA status");
	else if (rc == -ETIMEDOUT)
		fputs("Timed out waiting for a confirmed touch\n", stderr);
	return rc;
}

static int serve(struct sensor *s, struct marble_control *c, int dir, int irq)
{
	int rc = notify(c, "READY");
	while (!rc) {
		int event = next_event(c, -1, -1);
		switch (event) {
		case CLOSE_COMMAND:
			return 0;
		case WAIT_COMMAND:
		case WATCH_COMMAND:
			rc = monitor_sensor(s, c, dir, irq,
					    event == WATCH_COMMAND);
			if (!rc) {
				rc = notify(c, "TOUCH");
				break;
			}
			if (rc == -ESHUTDOWN)
				return 0;
			if (rc != -ECANCELED && rc != -ETIMEDOUT)
				return rc;
			/* An interrupted wait leaves the sensor asleep and claimed. */
			if (fprintf(c->protocol, "ERROR %d\n", -rc) < 0)
				return -EPIPE;
			rc = 0;
			break;
		case CANCEL_COMMAND:
			/* Completion can race the consumer's cancellation request. */
			break;
		default:
			return event < 0 ? event : -EPROTO;
		}
	}
	return rc;
}

int marble_test_sensor(Object root, Object app, uint32_t app_arch, int dir,
		       enum marble_mode mode, struct marble_control *control)
{
	struct sensor s = { .app = app,
			    .region = Object_NULL,
			    .app_arch = app_arch };
	int irq = -1, level;
	bool claimed = false, initialized = false;
	size_t mapped = 0;
	int rc = -EIO;
	if (app_arch != ELFCLASS64 && app_arch != ELFCLASS32)
		return -ENOEXEC;
	if (MinkCom_getMemoryObject(root, SHARED_BYTES, &s.region) ||
	    Object_isNull(s.region) ||
	    MinkCom_getMemoryObjectInfo(s.region, &s.shared, &mapped) ||
	    !s.shared || mapped < SHARED_BYTES)
		goto done;
	rc = check_build_info(&s);
	if (rc)
		goto done;
	irq = openat(dir, "irq", O_RDONLY | O_CLOEXEC);
	if (irq < 0) {
		rc = -errno;
		goto done;
	}
	rc = read_level(irq, &level);
	if (rc || level != -1) {
		rc = rc ? -EIO : -EBUSY;
		goto done;
	}
	if (mode == CHECK_CHALLENGE) {
		rc = check_enrollment_challenge(&s);
		goto done;
	}
	rc = sysfs_write(dir, "request_vreg", "enable");
	if (rc)
		goto done;
	claimed = true;
	rc = sysfs_write(dir, "device_prepare", "enable");
	if (rc)
		goto done;
	rc = run_zero_status(&s, SENSOR_INIT);
	if (rc)
		goto done;
	initialized = true;
	rc = run_zero_status(&s, SENSOR_SLEEP);
	if (rc)
		goto done;
	if (mode == CLAIM_SESSION) {
		rc = check_hardware_id(&s);
		if (!rc)
			rc = run_zero_status(&s, SENSOR_SLEEP);
		if (!rc)
			rc = serve(&s, control, dir, irq);
	} else {
		rc = monitor_sensor(&s, control, dir, irq, false);
	}
done:
	if (initialized && run_zero_status(&s, SENSOR_SLEEP))
		rc = -EIO;
	if (claimed && sysfs_write(dir, "request_vreg", "disable"))
		rc = -EIO;
	if (irq >= 0)
		close(irq);
	Object_RELEASE_IF(s.region);
	return rc;
}
