// SPDX-License-Identifier: MIT
/*
 * On-demand libcamera bridge for marble. The loopback protocol follows
 * bluseliu50's piano-camerad as integrated in yzddmr6/xiaomipad-8pro-mainline.
 * Copyright (c) 2026 bluseliu50 and piano mainline contributors.
 * See camera/COPYING for upstream revisions and the MIT notice.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/un.h>
#include <systemd/sd-login.h>
#include <unistd.h>

#include <gst/app/gstappsink.h>
#include <gst/video/video.h>

#include "marble-camera.h"

/* Marble extends the 0.15.4 reader count with capabilities and the selected mode.
 * Older loopbacks zero the rest of the event payload. */
struct client_usage {
	uint32_t count;
	uint32_t capabilities;
	uint32_t width, height, fps;
};
#define CLIENT_USAGE_CAP_SAFE_OUTPUT (1U << 0)
#define CLIENT_USAGE (V4L2_EVENT_PRIVATE_START + 0x08e00000 + 1)
/* Opt into the Marble loopback's two discrete preview intervals. */
#define CLIENT_USAGE_F_60_30 (1U << 31)

/* Private producer interface. Readers use standard V4L2 format negotiation. */
struct preview_mode {
	uint32_t width, height, max_fps;
};

#define MAX_PREVIEW_MODES 4
struct preview_modes {
	uint32_t count;
	struct preview_mode modes[MAX_PREVIEW_MODES];
};
#define SET_PREVIEW_MODES_3 _IOC(_IOC_WRITE, 'V', BASE_VIDIOC_PRIVATE, \
				  offsetof(struct preview_modes, modes[3]))
#define SET_PREVIEW_MODES _IOW('V', BASE_VIDIOC_PRIVATE, struct preview_modes)

struct camera_mode {
	struct preview_mode output;
	unsigned int capture_width, capture_height;
};

#define PARALLEL_THRESHOLD (8 * 1024 * 1024)
#define PREVIEW_WIDTH 1920
#define PREVIEW_HEIGHT 1080
#define UHD_WIDTH 3840
#define UHD_HEIGHT 2160

static const struct camera_model {
	const char *label;
	const char *id;
	GstVideoOrientationMethod portrait;
	unsigned int full_width;
	unsigned int full_height;
	bool native_1080p;
	bool front;
} cameras[] = {
	{ "Marble Rear Ultrawide", "/base/soc@0/cci@ac15000/i2c-bus@0/camera@1a",
	  GST_VIDEO_ORIENTATION_90L, 3272, 2464, true, false },
	{ "Marble Front", "/base/soc@0/cci@ac15000/i2c-bus@0/camera@10",
	  GST_VIDEO_ORIENTATION_90R, 2296, 1728, false, true },
	{ "Marble Rear Macro", "/base/soc@0/cci@ac16000/i2c-bus@0/camera@37",
	  GST_VIDEO_ORIENTATION_90L, 1592, 1200, false, false },
	{ "Marble Rear Main", "/base/soc@0/cci@ac15000/i2c-bus@1/camera@10",
	  GST_VIDEO_ORIENTATION_90R, 4616, 3472, true, false },
};

struct output_buffer {
	uint8_t *data;
	size_t length;
};

struct frame_copy {
	uint8_t *to;
	const uint8_t *from;
	size_t size;
	GAsyncQueue *jobs, *done;
	GThread *thread;
};

struct camera {
	const struct camera_model *model;
	int fd;
	const char *path;
	GstElement *pipeline;
	GstElement *rotate;
	bool software;
	uint8_t transform;
	GstBus *bus;
	atomic_bool received_frame;
	struct camera_mode modes[MAX_PREVIEW_MODES];
	unsigned int n_modes;
	struct camera_mode mode;
	unsigned int output_width;
	unsigned int output_height;
	unsigned int stream_fps;
	struct client_usage usage;
	uint8_t *packed;
	struct output_buffer buffers[4];
	struct frame_copy copy;
};

static int xioctl(int fd, unsigned long request, void *arg)
{
	int ret;
	do {
		ret = ioctl(fd, request, arg);
	} while (ret < 0 && errno == EINTR);
	return ret;
}

static bool publish(int fd, const uint8_t *frame, size_t frame_size)
{
	ssize_t n;

	/* A write is one V4L2 frame. A remainder would become a second frame. */
	do {
		n = write(fd, frame, frame_size);
	} while (n < 0 && errno == EINTR);
	if (n == (ssize_t)frame_size)
		return true;
	if (n >= 0) {
		fprintf(stderr, "Short V4L2 frame: %zd of %zu bytes", n, frame_size);
		fputc(10, stderr);
	} else {
		perror("write V4L2 frame");
	}
	return false;
}

static void close_output(struct camera *cam)
{
	for (size_t i = 0; i < G_N_ELEMENTS(cam->buffers); i++) {
		struct output_buffer *b = &cam->buffers[i];
		if (b->data)
			munmap(b->data, b->length);
		*b = (struct output_buffer){0};
	}
	if (cam->fd >= 0)
		close(cam->fd);
	cam->fd = -1;
}

/* With SAFE_OUTPUT, STREAMON followed by DQBUF reserves a slot even
 * for the first frame after a producer reconnect. */
static bool map_output(struct camera *cam, size_t size)
{
	struct v4l2_requestbuffers req = {
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP,
		.count = G_N_ELEMENTS(cam->buffers),
	};

	if (xioctl(cam->fd, VIDIOC_REQBUFS, &req) < 0 ||
	    !(req.capabilities & V4L2_BUF_CAP_SUPPORTS_MMAP) ||
	    req.count != G_N_ELEMENTS(cam->buffers))
		return false;
	for (unsigned int i = 0; i < req.count; i++) {
		struct v4l2_buffer b = { .type = req.type, .index = i, .memory = req.memory };
		if (xioctl(cam->fd, VIDIOC_QUERYBUF, &b) < 0 || b.length < size)
			return false;
		void *ptr = mmap(NULL, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, cam->fd, b.m.offset);
		if (ptr == MAP_FAILED)
			return false;
		cam->buffers[i] = (struct output_buffer){ ptr, b.length };
	}
	return xioctl(cam->fd, VIDIOC_STREAMON, &req.type) == 0;
}

static gpointer copy_worker(gpointer data)
{
	struct frame_copy *copy = data;

	while (g_async_queue_pop(copy->jobs) == copy) {
		memcpy(copy->to, copy->from, copy->size);
		g_async_queue_push(copy->done, copy);
	}
	return NULL;
}

/* Split large GPU reads across two cores. Join before QBUF or unmapping
 * the source. The helper inherits the callback's readback affinity. */
static void copy_frame(struct frame_copy *copy, uint8_t *to, const uint8_t *from, size_t size)
{
	if (!copy->jobs) {
		copy->jobs = g_async_queue_new();
		copy->done = g_async_queue_new();
		copy->thread = g_thread_try_new("camera-copy", copy_worker, copy, NULL);
	}
	if (!copy->thread) {
		memcpy(to, from, size);
		return;
	}
	copy->size = size / 2;
	copy->to = to;
	copy->from = from;
	g_async_queue_push(copy->jobs, copy);
	memcpy(to + copy->size, from + copy->size, size - copy->size);
	g_async_queue_pop(copy->done);
}

static bool publish_mapped(struct camera *cam, const uint8_t *frame, size_t size)
{
	struct v4l2_buffer b = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT, .memory = V4L2_MEMORY_MMAP };

	if (xioctl(cam->fd, VIDIOC_DQBUF, &b) < 0) {
		/* A slow client can hold the entire queue. Drop this frame. */
		if (errno == EAGAIN)
			return true;
		perror("dequeue V4L2 output");
		return false;
	}
	if (b.index >= G_N_ELEMENTS(cam->buffers) || cam->buffers[b.index].length < size) {
		fprintf(stderr, "Invalid V4L2 output buffer %u\n", b.index);
		return false;
	}
	uint8_t *dest = cam->buffers[b.index].data;
	if (size <= PARALLEL_THRESHOLD || frame == cam->packed)
		memcpy(dest, frame, size);
	else
		copy_frame(&cam->copy, dest, frame, size);
	b.bytesused = size;
	b.timestamp = (struct timeval){0};
	if (xioctl(cam->fd, VIDIOC_QBUF, &b) < 0) {
		if (errno == EAGAIN)
			return true;
		perror("queue V4L2 output");
		return false;
	}
	return true;
}

static bool publish_frame(struct camera *cam, const uint8_t *frame, size_t frame_size)
{
	return cam->buffers[0].data ? publish_mapped(cam, frame, frame_size) :
		publish(cam->fd, frame, frame_size);
}

static bool publish_black(struct camera *cam)
{
	size_t frame_size = cam->output_width * cam->output_height * 2;

	/* Studio-range YUYV: Y=16, Cb=Cr=128. */
	for (size_t i = 0; i < frame_size; i += 2) {
		cam->packed[i] = 16;
		cam->packed[i + 1] = 128;
	}
	return publish_frame(cam, cam->packed, frame_size);
}

static bool has_sensor_mode(const struct camera *cam, unsigned int width, unsigned int height)
{
	g_autofree char *path = marble_camera_sensor_path(cam->path);
	struct v4l2_subdev_mbus_code_enum code = { .which = V4L2_SUBDEV_FORMAT_ACTIVE };
	struct v4l2_subdev_frame_size_enum size = { .which = V4L2_SUBDEV_FORMAT_ACTIVE };
	int fd = path ? open(path, O_RDONLY | O_CLOEXEC) : -1;
	bool found = false;

	/* Marble sensors expose a single RAW code on pad 0. */
	if (fd < 0)
		return false;
	if (xioctl(fd, VIDIOC_SUBDEV_ENUM_MBUS_CODE, &code) == 0) {
		size.code = code.code;
		while (xioctl(fd, VIDIOC_SUBDEV_ENUM_FRAME_SIZE, &size) == 0) {
			if (size.min_width == width && size.min_height == height) {
				found = true;
				break;
			}
			size.index++;
		}
	}
	close(fd);
	return found;
}

/* Keep the ISP input and output in landscape order. Only the loopback
 * dimensions follow the current display orientation. */
static void build_modes(struct camera *cam)
{
	unsigned int width = cam->model->full_width, height = cam->model->full_height;
	struct camera_mode preview = {
		{ PREVIEW_WIDTH, PREVIEW_HEIGHT, 30 }, width, height,
	};

	if (cam->model->front && has_sensor_mode(cam, 2304, 1296)) {
		preview.capture_width = PREVIEW_WIDTH;
		preview.capture_height = PREVIEW_HEIGHT;
		preview.output.max_fps = 60;
	} else if (cam->model->native_1080p) {
		/* The software ISP reserves eight columns for packed RAW10. */
		preview.capture_width = 1912;
		preview.capture_height = PREVIEW_HEIGHT;
		if (has_sensor_mode(cam, 1920, 1080))
			preview.output.max_fps = 60;
	}
	cam->modes[cam->n_modes++] = preview;

	if (cam->model->front && has_sensor_mode(cam, 4608, 3456)) {
		width = 4600;
		height = 3456;
	}
	if (width >= UHD_WIDTH && height >= UHD_HEIGHT) {
		/* The simple pipeline picks the smallest readout covering UHD. */
		unsigned int fps = 30;
		if (cam->model->front && has_sensor_mode(cam, 4096, 2304))
			fps = 45;
		else if (!cam->model->front && has_sensor_mode(cam, 4624, 2608))
			fps = 60;
		cam->modes[cam->n_modes++] = (struct camera_mode) {
			{ UHD_WIDTH, UHD_HEIGHT, fps }, UHD_WIDTH, UHD_HEIGHT,
		};
	}
	cam->modes[cam->n_modes++] = (struct camera_mode) {
		{ width, height, 30 }, width, height,
	};
	/* Leave the original three slots in place for older loopbacks. */
	if (cam->model->front && has_sensor_mode(cam, 3072, 1712))
		cam->modes[cam->n_modes++] = (struct camera_mode) {
			{ 3008, 1692, 60 }, 3008, 1692,
		};
}

/* Called only with the streaming callback stopped. */
static bool select_mode(struct camera *cam, unsigned int width, unsigned int height, unsigned int fps)
{
	for (unsigned int i = 0; i < cam->n_modes; i++) {
		const struct camera_mode *mode = &cam->modes[i];
		if (mode->output.width != MAX(width, height) || mode->output.height != MIN(width, height))
			continue;
		if (fps && fps != 30 && fps != mode->output.max_fps)
			break;
		cam->mode = *mode;
		/* A 4096-wide ISP output needs eight more RAW columns. This
		 * selects the wider 4608x2592 window for front UHD at 30 fps. */
		if (cam->model->front && mode->output.max_fps == 45 && fps == 30) {
			cam->mode.capture_width = 4096;
			cam->mode.capture_height = 2304;
		}
		cam->output_width = width;
		cam->output_height = height;
		cam->stream_fps = fps ? fps : mode->output.max_fps;
		cam->packed = g_realloc(cam->packed, width * height * 2);
		return true;
	}
	fprintf(stderr, "%s: unsupported YUYV output %ux%u at %u fps\n", cam->path, width, height, fps);
	return false;
}

static struct v4l2_format output_format(unsigned int width, unsigned int height)
{
	return (struct v4l2_format) {
		.type = V4L2_BUF_TYPE_VIDEO_OUTPUT,
		.fmt.pix = {
			.width = width,
			.height = height,
			.pixelformat = V4L2_PIX_FMT_YUYV,
			.field = V4L2_FIELD_NONE,
			.bytesperline = width * 2,
			.sizeimage = width * height * 2,
			.colorspace = V4L2_COLORSPACE_SMPTE170M,
		},
	};
}

static bool read_usage(struct camera *cam)
{
	struct v4l2_event ev;

	while (xioctl(cam->fd, VIDIOC_DQEVENT, &ev) == 0) {
		if (ev.type == CLIENT_USAGE)
			memcpy(&cam->usage, ev.u.data, sizeof(cam->usage));
	}
	/* The V4L2 core returns ENOENT after the last queued event. */
	if (errno != ENOENT && errno != EAGAIN) {
		perror("read v4l2loopback capture usage");
		return false;
	}
	if (!cam->usage.count || (cam->buffers[0].data && cam->usage.width))
		return true;

	/* Single-size loopbacks only report the number of active readers. */
	cam->usage.width = cam->output_width;
	cam->usage.height = cam->output_height;
	cam->usage.fps = cam->mode.output.max_fps;
	if (cam->usage.fps == 60) {
		struct v4l2_streamparm parm = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
		if (xioctl(cam->fd, VIDIOC_G_PARM, &parm) < 0) {
			perror("read negotiated V4L2 frame interval");
			return false;
		}
		struct v4l2_fract tpf = parm.parm.output.timeperframe;
		if (tpf.numerator == 1 && tpf.denominator == 30)
			cam->usage.fps = 30;
	}
	return true;
}

static bool open_output(struct camera *cam, unsigned int width, unsigned int height)
{
	struct v4l2_format fmt = output_format(width, height);
	const struct v4l2_pix_format *pix = &fmt.fmt.pix;
	struct v4l2_streamparm parm = { .type = V4L2_BUF_TYPE_VIDEO_OUTPUT };
	struct v4l2_event_subscription sub = {
		.type = CLIENT_USAGE, .flags = V4L2_EVENT_SUB_FL_SEND_INITIAL,
	};

	cam->fd = open(cam->path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	if (cam->fd < 0) {
		perror(cam->path);
		return false;
	}
	if (xioctl(cam->fd, VIDIOC_S_FMT, &fmt) < 0) {
		perror("configure V4L2 output");
		return false;
	}
	/* A reader may acquire the current format while the writer is reopening. */
	if (pix->pixelformat != V4L2_PIX_FMT_YUYV || !pix->width || !pix->height ||
	    pix->bytesperline != pix->width * 2 || pix->sizeimage != pix->bytesperline * pix->height) {
		fprintf(stderr, "%s did not accept tightly packed YUYV\n", cam->path);
		return false;
	}
	if (!select_mode(cam, pix->width, pix->height, 0))
		return false;
	parm.parm.output.timeperframe.numerator = 1;
	parm.parm.output.timeperframe.denominator = cam->mode.output.max_fps;
	if (xioctl(cam->fd, VIDIOC_S_PARM, &parm) < 0) {
		perror("configure V4L2 output frame interval");
		return false;
	}
	if (cam->mode.output.max_fps == 60)
		sub.flags |= CLIENT_USAGE_F_60_30;
	if (xioctl(cam->fd, VIDIOC_SUBSCRIBE_EVENT, &sub) < 0) {
		perror("subscribe to loopback capture usage");
		return false;
	}
	cam->usage = (struct client_usage){0};
	return read_usage(cam);
}

static int register_modes(int fd, struct preview_modes *formats)
{
	int ret = xioctl(fd, SET_PREVIEW_MODES, formats);

	if (ret == 0 || errno != ENOTTY)
		return ret;

	/* Older modules support three sizes and only 30/60 fps. */
	formats->count = MIN(formats->count, 3U);
	for (unsigned int i = 0; i < formats->count; i++) {
		if (formats->modes[i].max_fps == 45)
			formats->modes[i].max_fps = 30;
	}
	return xioctl(fd, SET_PREVIEW_MODES_3, formats);
}

static bool setup_output(struct camera *cam, unsigned int width, unsigned int height)
{
	struct preview_modes formats = { .count = cam->n_modes };
	size_t largest = 0;

	if (!open_output(cam, width, height))
		return false;
	for (unsigned int i = 0; i < formats.count; i++) {
		struct preview_mode mode = cam->modes[i].output;
		largest = MAX(largest, mode.width * mode.height * 2);
		if (cam->output_width < cam->output_height)
			mode = (struct preview_mode){ mode.height, mode.width, mode.max_fps };
		formats.modes[i] = mode;
	}
	if (cam->usage.capabilities & CLIENT_USAGE_CAP_SAFE_OUTPUT) {
		if (register_modes(cam->fd, &formats) == 0) {
			if (map_output(cam, largest)) {
				/* STREAMON also restores a reader across a writer restart. */
				if (!read_usage(cam))
					return false;
				return !cam->usage.count || select_mode(cam, cam->usage.width,
								       cam->usage.height, cam->usage.fps);
			}
			/* A failed REQBUFS or mmap needs a fresh descriptor for write(). */
			fprintf(stderr, "%s: cannot map camera buffers, using one size\n", cam->path);
			close_output(cam);
			if (!open_output(cam, width, height))
				return false;
		} else if (errno != ENOTTY) {
			perror("register V4L2 camera sizes, using one size");
		}
	}
	/* A write starts the stream on older loopbacks. */
	if (!publish_black(cam) || !read_usage(cam))
		return false;
	if (cam->usage.count)
		cam->stream_fps = cam->usage.fps;
	return true;
}

static bool select_camera(struct camera *cam)
{
	struct v4l2_capability cap = {0};
	int fd = open(cam->path, O_RDWR | O_CLOEXEC | O_NONBLOCK);

	if (fd < 0) {
		perror(cam->path);
		return false;
	}
	int ret = xioctl(fd, VIDIOC_QUERYCAP, &cap);
	close(fd);
	if (ret < 0) {
		perror("VIDIOC_QUERYCAP");
		return false;
	}
	if (!strcmp((const char *)cap.driver, "v4l2 loopback")) {
		for (size_t i = 0; i < G_N_ELEMENTS(cameras); i++)
			if (!strcmp((const char *)cap.card, cameras[i].label))
				cam->model = &cameras[i];
	}
	if (!cam->model) {
		fprintf(stderr, "Unrecognized camera output '%s' (%s)\n", cap.card, cap.driver);
		return false;
	}
	build_modes(cam);
	return true;
}

static void notify_device(int fd)
{
	struct stat st;
	char path[96];
	int event_fd;

	if (fstat(fd, &st) < 0) {
		perror("stat camera device");
		return;
	}
	snprintf(path, sizeof(path), "/sys/dev/char/%u:%u/uevent",
		 major(st.st_rdev), minor(st.st_rdev));
	event_fd = open(path, O_WRONLY | O_CLOEXEC);
	if (event_fd < 0 || write(event_fd, "change", 6) != 6)
		perror("notify udev of capture capability");
	if (event_fd >= 0)
		close(event_fd);
}

/* Reading a 1080p GL pixel buffer on Marble's A510 cores takes longer
 * than a frame. Limit only the readback to the allowed A710/X2 cores.
 * GStreamer can reuse this thread after the stream stops. */
static bool begin_readback(cpu_set_t *saved)
{
	cpu_set_t fast;

	if (sched_getaffinity(0, sizeof(*saved), saved) < 0)
		return false;
	fast = *saved;
	for (int cpu = 0; cpu < 4; cpu++)
		CPU_CLR(cpu, &fast);
	if (CPU_EQUAL(&fast, saved) || !CPU_COUNT(&fast))
		return false;
	return sched_setaffinity(0, sizeof(fast), &fast) == 0;
}

static GstFlowReturn new_sample(GstAppSink *sink, gpointer data)
{
	struct camera *cam = data;
	g_autoptr(GstSample) sample = gst_app_sink_pull_sample(sink);
	GstVideoInfo info;
	GstVideoMeta *meta;
	GstBuffer *buffer;
	GstMapInfo map;
	gsize offset;
	gint stride;
	unsigned int width = cam->output_width;
	unsigned int height = cam->output_height;
	unsigned int row_size = width * 2;
	unsigned int frame_size = row_size * height;
	bool published = false;

	if (!sample)
		return GST_FLOW_EOS;
	buffer = gst_sample_get_buffer(sample);
	if (!buffer || !gst_video_info_from_caps(&info, gst_sample_get_caps(sample)) ||
	    GST_VIDEO_INFO_FORMAT(&info) != GST_VIDEO_FORMAT_YUY2 ||
	    info.width != (gint)width || info.height != (gint)height)
		return GST_FLOW_NOT_NEGOTIATED;
	if (GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_CORRUPTED))
		return GST_FLOW_OK;
	meta = gst_buffer_get_video_meta(buffer);
	offset = meta ? meta->offset[0] : info.offset[0];
	stride = meta ? meta->stride[0] : info.stride[0];
	if (!gst_buffer_map(buffer, &map, GST_MAP_READ))
		return GST_FLOW_ERROR;
	if (stride >= (gint)row_size && offset <= map.size &&
	    (guint64)stride * (height - 1) + row_size <= map.size - offset) {
		const uint8_t *frame = map.data + offset;
		cpu_set_t saved;
		bool restore = !cam->software && begin_readback(&saved);

		if ((unsigned int)stride != row_size) {
			for (unsigned int y = 0; y < height; y++)
				memcpy(cam->packed + y * row_size,
				       frame + (gsize)y * stride, row_size);
			frame = cam->packed;
		}
		published = publish_frame(cam, frame, frame_size);
		if (restore && sched_setaffinity(0, sizeof(saved), &saved) < 0)
			perror("restore camera thread affinity");
	} else {
		fprintf(stderr, "Incomplete or unsupported YUY2 buffer layout\n");
	}
	gst_buffer_unmap(buffer, &map);
	if (published)
		atomic_store(&cam->received_frame, true);
	return published ? GST_FLOW_OK : GST_FLOW_ERROR;
}

static void set_transform(struct camera *cam, uint8_t transform)
{
	/* The front lens sees the same physical turn from the opposite side. */
	unsigned int turn = cam->model->front ? 4 - transform : transform;
	GstVideoOrientationMethod direction = (cam->model->portrait + turn) % 4;

	cam->transform = transform;
	if (!cam->rotate)
		return;
	if (cam->software) {
		g_object_set(cam->rotate, "video-direction", direction, NULL);
		return;
	}

	/* gltransformation scales along the source axes before rotating in
	 * the output viewport. Fit both axes with one pixel scale. */
	bool swap = direction % 2;
	double fit = MIN((double)(swap ? cam->output_height : cam->output_width) / cam->mode.capture_width,
			 (double)(swap ? cam->output_width : cam->output_height) / cam->mode.capture_height);
	g_object_set(cam->rotate, "rotation-z", 90.0 * direction,
		     "scale-x", fit * cam->mode.capture_width / cam->output_width,
		     "scale-y", fit * cam->mode.capture_height / cam->output_height, NULL);
}

static bool start_camera(struct camera *cam)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GstElement) source = NULL, sink = NULL;
	char rate[32] = "";

	/* Request the interval at the sensor. Fixed-rate modes use their
	 * native timing, which can be slightly slower than exactly 30 fps. */
	if (cam->mode.output.max_fps > 30)
		g_snprintf(rate, sizeof(rate), ",framerate=%u/1", cam->stream_fps);

	/* Keep one frame in flight while the previous GL buffer is copied.
	 * Pace high-rate and large frames by source timestamp to avoid bursts. */
	bool parallel = cam->buffers[0].data && !cam->software &&
		(cam->stream_fps > 30 || cam->output_width * cam->output_height * 2 > PARALLEL_THRESHOLD);
	g_autofree char *gpu = g_strdup_printf(
		"glupload ! gltransformation name=rotate ortho=true ! "
		"video/x-raw(memory:GLMemory),width=%u,height=%u,pixel-aspect-ratio=1/1 ! "
		"glcolorconvert ! gldownload%s", cam->output_width, cam->output_height,
		parallel ? " ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0" : "");
	g_autofree char *description = g_strdup_printf(
		"libcamerasrc name=sensor ! video/x-raw,width=%u,height=%u,pixel-aspect-ratio=1/1%s%s ! %s ! "
		"video/x-raw,format=YUY2,colorimetry=bt601,width=%u,height=%u,pixel-aspect-ratio=1/1 ! "
		"appsink name=out emit-signals=true %s max-buffers=1 drop=true",
		cam->mode.capture_width, cam->mode.capture_height, cam->software ? "" : ",format=RGBA", rate,
		cam->software ? "videoflip name=rotate ! videoscale add-borders=true ! videoconvert" : gpu,
		cam->output_width, cam->output_height, parallel ? "sync=true processing-deadline=0" : "sync=false");
	cam->pipeline = gst_parse_launch(description, &error);
	if (error || !cam->pipeline) {
		fprintf(stderr, "Create camera pipeline: %s\n", error ? error->message : "failed");
		return false;
	}
	source = gst_bin_get_by_name(GST_BIN(cam->pipeline), "sensor");
	cam->rotate = gst_bin_get_by_name(GST_BIN(cam->pipeline), "rotate");
	set_transform(cam, cam->transform);
	sink = gst_bin_get_by_name(GST_BIN(cam->pipeline), "out");
	g_object_set(source, "camera-name", cam->model->id, NULL);
	g_signal_connect(sink, "new-sample", G_CALLBACK(new_sample), cam);
	cam->bus = gst_element_get_bus(cam->pipeline);
	atomic_store(&cam->received_frame, false);
	return gst_element_set_state(cam->pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
}

enum camera_failure {
	CAMERA_OK,
	PIPELINE_FAILED,
	SENSOR_UNAVAILABLE,
	SENSOR_BUSY,
};

static enum camera_failure bus_failure(struct camera *cam)
{
	g_autoptr(GstMessage) msg = NULL;

	if (!cam->bus)
		return CAMERA_OK;
	msg = gst_bus_pop_filtered(cam->bus, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
	if (!msg)
		return CAMERA_OK;
	if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
		g_autoptr(GError) error = NULL;
		gst_message_parse_error(msg, &error, NULL);
		fprintf(stderr, "%s: %s\n", cam->model->id, error->message);
		if (error->domain == GST_RESOURCE_ERROR &&
		    g_strcmp0(GST_OBJECT_NAME(GST_MESSAGE_SRC(msg)), "sensor") == 0)
			return error->code == GST_RESOURCE_ERROR_BUSY ? SENSOR_BUSY : SENSOR_UNAVAILABLE;
	} else {
		fprintf(stderr, "%s: camera stream ended\n", cam->model->id);
	}
	return PIPELINE_FAILED;
}

static void stop_camera(struct camera *cam)
{
	if (cam->pipeline) {
		/* Wait for the streaming callback before reusing the scratch frame. */
		gst_element_set_state(cam->pipeline, GST_STATE_NULL);
		gst_clear_object(&cam->pipeline);
	}
	gst_clear_object(&cam->bus);
	if (cam->copy.thread) {
		g_async_queue_push(cam->copy.jobs, cam);
		g_thread_join(cam->copy.thread);
		cam->copy.thread = NULL;
	}
	g_clear_pointer(&cam->copy.jobs, g_async_queue_unref);
	g_clear_pointer(&cam->copy.done, g_async_queue_unref);
	gst_clear_object(&cam->rotate);
}

struct rotation {
	int fd;
	uid_t uid;
	bool received;
	gint64 next_check;
};

static void disconnect_rotation(struct rotation *rotation, struct camera *cam)
{
	if (rotation->fd >= 0)
		close(rotation->fd);
	rotation->fd = -1;
	set_transform(cam, 0);
}

static void check_session(struct rotation *rotation, struct camera *cam)
{
	struct sockaddr_un address = { .sun_family = AF_UNIX };
	struct ucred peer;
	socklen_t size = sizeof(peer);
	uid_t uid;
	int fd;

	/* Check for seat changes even if the previous desktop stays logged in. */
	rotation->next_check = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
	if (sd_seat_get_active("seat0", NULL, &uid) < 0) {
		disconnect_rotation(rotation, cam);
		return;
	}
	/* Reconnect if the helper never sent the initial orientation. */
	if (rotation->fd >= 0 && rotation->uid == uid && rotation->received)
		return;
	disconnect_rotation(rotation, cam);
	snprintf(address.sun_path, sizeof(address.sun_path),
		 "/run/user/%u/" ROTATION_SOCKET, uid);
	fd = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return;
	if (connect(fd, (struct sockaddr *)&address, sizeof(address)) < 0 ||
	    getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &peer, &size) < 0 || peer.uid != uid) {
		close(fd);
		return;
	}
	rotation->fd = fd;
	rotation->uid = uid;
	rotation->received = false;
}

static void read_rotation(struct rotation *rotation, struct camera *cam)
{
	uint8_t turns[32];
	ssize_t count = read(rotation->fd, turns, sizeof(turns));

	if (count < 0 && (errno == EINTR || errno == EAGAIN))
		return;
	if (count <= 0 || turns[count - 1] > 3) {
		disconnect_rotation(rotation, cam);
		return;
	}
	rotation->received = true;
	set_transform(cam, turns[count - 1]);
}

static bool output_needs_resize(const struct camera *cam)
{
	return (cam->output_width > cam->output_height) != (cam->transform % 2 != 0);
}

static bool resize_idle_output(struct camera *cam)
{
	bool landscape = cam->transform % 2;
	unsigned int width = landscape ? PREVIEW_WIDTH : PREVIEW_HEIGHT;
	unsigned int height = landscape ? PREVIEW_HEIGHT : PREVIEW_WIDTH;
	struct v4l2_format fmt = output_format(width, height);

	/* STREAMOFF can precede the reader releasing its format and buffers. */
	if (xioctl(cam->fd, VIDIOC_TRY_FMT, &fmt) < 0 ||
	    fmt.fmt.pix.width != width || fmt.fmt.pix.height != height)
		return true;

	close_output(cam);
	if (!setup_output(cam, width, height))
		return false;
	notify_device(cam->fd);
	return true;
}

static int run(struct camera *cam, int signal_fd)
{
	struct rotation rotation = { .fd = -1 };
	int backoff = 0;
	gint64 wake = 0;
	gint64 next_resize = 0;

	for (;;) {
		GPollFD bus_fd = { .fd = -1 };
		gint64 now = g_get_monotonic_time();
		enum camera_failure failure = CAMERA_OK;

		if (now >= rotation.next_check)
			check_session(&rotation, cam);
		if (!cam->usage.count && output_needs_resize(cam) && now >= next_resize) {
			if (!resize_idle_output(cam))
				return 1;
			next_resize = now + 250000;
		}
		if (cam->usage.count && now >= wake) {
			if (!cam->pipeline) {
				if (!start_camera(cam)) {
					failure = bus_failure(cam);
					if (failure == CAMERA_OK)
						failure = PIPELINE_FAILED;
				}
			} else if (!atomic_exchange(&cam->received_frame, false)) {
				fprintf(stderr, "%s: no complete frame in 10 seconds\n", cam->model->id);
				failure = PIPELINE_FAILED;
			} else {
				backoff = 0;
			}
			wake = now + 10 * G_USEC_PER_SEC;
		}
		if (failure == CAMERA_OK)
			failure = bus_failure(cam);
		if (failure != CAMERA_OK) {
			stop_camera(cam);
			if (!cam->software && failure == PIPELINE_FAILED) {
				fprintf(stderr, "%s: retrying with software rotation\n", cam->path);
				cam->software = true;
			}
			/* The previous lens may still be releasing CAMSS. Give it one
			 * short retry, then use normal backoff for persistent contention. */
			if (failure == SENSOR_BUSY && !backoff) {
				wake = g_get_monotonic_time() + 50000;
				backoff = 1;
			} else {
				backoff = MAX(backoff, 1);
				wake = g_get_monotonic_time() + backoff * G_USEC_PER_SEC;
				backoff = MIN(backoff * 2, 30);
			}
		}
		if (cam->bus)
			gst_bus_get_pollfd(cam->bus, &bus_fd);
		struct pollfd fds[] = {
			{ .fd = cam->fd, .events = POLLPRI },
			{ .fd = signal_fd, .events = POLLIN },
			{ .fd = bus_fd.fd, .events = POLLIN },
			{ .fd = rotation.fd, .events = POLLIN },
		};
		gint64 deadline = rotation.next_check;
		if (cam->usage.count)
			deadline = MIN(deadline, wake);
		else if (output_needs_resize(cam))
			deadline = MIN(deadline, next_resize);
		int timeout = MAX(0, deadline - g_get_monotonic_time() + 999) / 1000;
		if (poll(fds, G_N_ELEMENTS(fds), timeout) < 0) {
			if (errno == EINTR)
				continue;
			perror("poll camera");
			return 1;
		}
		if (fds[1].revents)
			return 0;
		if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			fprintf(stderr, "V4L2 output disconnected\n");
			return 1;
		}
		if (fds[3].revents) {
			read_rotation(&rotation, cam);
			next_resize = 0;
			if (!cam->pipeline && !backoff)
				wake = 0;
		}
		if (fds[0].revents & POLLPRI) {
			bool was_active = cam->usage.count != 0;
			if (!read_usage(cam))
				return 1;
			bool active = cam->usage.count != 0;
			/* A fast reopen can coalesce stop and start into one usage event. */
			bool changed = cam->usage.width != cam->output_width ||
				cam->usage.height != cam->output_height || cam->usage.fps != cam->stream_fps;
			if (was_active && (!active || changed)) {
				stop_camera(cam);
				next_resize = 0;
				backoff = 0;
			}
			if (active && (!was_active || changed)) {
				if (!select_mode(cam, cam->usage.width, cam->usage.height, cam->usage.fps))
					return 1;
				cam->software = false;
				/* Bound initial orientation lookup so a stalled session cannot block capture. */
				wake = rotation.fd >= 0 && !rotation.received ? g_get_monotonic_time() + 250000 : 0;
			}
		}
	}
}

int marble_camera_main(int argc, char **argv)
{
	static struct camera cam;
	sigset_t signals;
	int result = 1;

	if (argc != 2) {
		fprintf(stderr, "Usage: %s /dev/videoN\n", argv[0]);
		return 2;
	}
	sigemptyset(&signals);
	sigaddset(&signals, SIGTERM);
	sigaddset(&signals, SIGINT);
	if (sigprocmask(SIG_BLOCK, &signals, NULL) < 0) {
		perror("block termination signals");
		return 1;
	}
	int signal_fd = signalfd(-1, &signals, SFD_CLOEXEC);
	if (signal_fd < 0) {
		perror("signalfd");
		return 1;
	}
	/* The system worker has no desktop display connection. */
	g_setenv("GST_GL_WINDOW", "surfaceless", FALSE);
	g_setenv("GST_GL_PLATFORM", "egl", FALSE);
	g_setenv("GST_GL_API", "gles2", FALSE);
	gst_init(NULL, NULL);
	cam.path = argv[1];
	cam.fd = -1;
	if (select_camera(&cam) && setup_output(&cam, PREVIEW_HEIGHT, PREVIEW_WIDTH)) {
		notify_device(cam.fd);
		result = run(&cam, signal_fd);
		stop_camera(&cam);
	}
	close_output(&cam);
	g_free(cam.packed);
	close(signal_fd);
	return result;
}
