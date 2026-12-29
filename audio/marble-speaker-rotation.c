// SPDX-FileCopyrightText: 2026 GhfunNiHe
// SPDX-License-Identifier: LicenseRef-MITNC-1.1
// Rights-Reserved: TDM reserved under EU 2019/790 Art. 4(3), subject to LICENSES/LicenseRef-MITNC-1.1.txt
#include <errno.h>
#include <pipewire/pipewire.h>
#include <signal.h>
#include <spa/param/props.h>
#include <spa/pod/builder.h>
#include <spa/utils/string.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "marble-rotation.h"

/* Keep PulseAudio clients linked to a real sink. WirePlumber numbers its
 * own graphs from zero, so use a separate order for the channel swap. */
#define SPEAKER_SINK "alsa_output.platform-sound.HiFi__Speaker__sink"
#define SWAP_PARAM "audioconvert.filter-graph.100"
static const char swap_graph[] =
	"{ nodes = [ { type = builtin name = left label = copy }"
	"            { type = builtin name = right label = copy } ]"
	"  inputs = [ \"left:In\" \"right:In\" ] outputs = [ \"right:Out\" \"left:Out\" ] }";

struct speakers {
	struct marble_rotation rotation;
	struct pw_main_loop *main;
	struct pw_loop *loop;
	struct pw_core *core;
	struct pw_registry *registry;
	struct pw_node *sink;
	uint32_t sink_id;
	int swapped, stop_seq;
	bool stopping;
	struct spa_source *socket, *retry;
};

static void route(struct speakers *speakers)
{
	uint8_t buffer[512];
	struct spa_pod_builder b = SPA_POD_BUILDER_INIT(buffer, sizeof(buffer));
	struct spa_pod_frame props, params;
	uint8_t turn = speakers->rotation.transform;
	/* PCM left drives the top edge. At 90 degrees the USB port is on the left. */
	bool swap = !speakers->stopping && (turn == 1 || turn == 2);

	if (!speakers->sink || speakers->swapped == swap)
		return;
	spa_pod_builder_push_object(&b, &props, SPA_TYPE_OBJECT_Props, SPA_PARAM_Props);
	spa_pod_builder_prop(&b, SPA_PROP_params, 0);
	spa_pod_builder_push_struct(&b, &params);
	spa_pod_builder_add(&b, SPA_POD_String(SWAP_PARAM), SPA_POD_String(swap ? swap_graph : ""), NULL);
	spa_pod_builder_pop(&b, &params);
	int res = pw_node_set_param(speakers->sink, SPA_PARAM_Props, 0, spa_pod_builder_pop(&b, &props));
	if (res < 0) {
		fprintf(stderr, "Cannot update Marble speaker channels: %s\n", strerror(-res));
		pw_main_loop_quit(speakers->main);
		return;
	}
	speakers->swapped = swap;
}

static void node_added(void *data, uint32_t id, uint32_t permissions, const char *type,
		       uint32_t version, const struct spa_dict *props)
{
	struct speakers *speakers = data;

	(void)permissions;
	if (speakers->stopping || speakers->sink || !props || strcmp(type, PW_TYPE_INTERFACE_Node) ||
	    !spa_streq(spa_dict_lookup(props, PW_KEY_NODE_NAME), SPEAKER_SINK) ||
	    !spa_streq(spa_dict_lookup(props, PW_KEY_MEDIA_CLASS), "Audio/Sink"))
		return;
	version = SPA_MIN(version, (uint32_t)PW_VERSION_NODE);
	speakers->sink = pw_registry_bind(speakers->registry, id, type, version, 0);
	if (!speakers->sink) {
		perror("Bind Marble speakers");
		pw_main_loop_quit(speakers->main);
		return;
	}
	speakers->sink_id = id;
	/* A previous process may have exited without clearing its graph. */
	speakers->swapped = -1;
	route(speakers);
}

static void node_removed(void *data, uint32_t id)
{
	struct speakers *speakers = data;

	if (speakers->sink && speakers->sink_id == id) {
		pw_proxy_destroy((struct pw_proxy *)speakers->sink);
		speakers->sink = NULL;
	}
}

static void core_error(void *data, uint32_t id, int seq, int res, const char *message)
{
	struct speakers *speakers = data;
	(void)seq;
	if (id == PW_ID_CORE || res == -EPIPE ||
	    (speakers->sink && id == pw_proxy_get_id((struct pw_proxy *)speakers->sink))) {
		fprintf(stderr, "PipeWire connection failed: %s\n", message);
		pw_main_loop_quit(speakers->main);
	}
}

static void core_done(void *data, uint32_t id, int seq)
{
	struct speakers *speakers = data;
	if (speakers->stopping && id == PW_ID_CORE && seq == speakers->stop_seq)
		pw_main_loop_quit(speakers->main);
}

static void stop(void *data, int signal)
{
	struct speakers *speakers = data;
	(void)signal;
	/* The hardware node outlives this client. Flush the reset before exit. */
	speakers->stopping = true;
	route(speakers);
	speakers->stop_seq = pw_core_sync(speakers->core, PW_ID_CORE, 0);
	if (speakers->stop_seq < 0)
		pw_main_loop_quit(speakers->main);
}

static void retry_connection(struct speakers *speakers)
{
	struct timespec delay = { .tv_sec = 2 };
	pw_loop_update_timer(speakers->loop, speakers->retry, &delay, NULL, false);
}

static void rotation_ready(void *data, int fd, uint32_t mask)
{
	struct speakers *speakers = data;
	(void)fd;
	(void)mask;
	if (!marble_rotation_read(&speakers->rotation)) {
		pw_loop_destroy_source(speakers->loop, speakers->socket);
		speakers->socket = NULL;
		retry_connection(speakers);
	}
	route(speakers);
}

static void connect_display(void *data, uint64_t expirations)
{
	struct speakers *speakers = data;
	struct marble_rotation *rotation = &speakers->rotation;
	(void)expirations;

	/* A connection is ready only after the first transform arrives. */
	if (speakers->stopping || rotation->received)
		return;
	if (speakers->socket) {
		pw_loop_destroy_source(speakers->loop, speakers->socket);
		speakers->socket = NULL;
	}
	retry_connection(speakers);
	if (!marble_rotation_connect(rotation, getenv("XDG_RUNTIME_DIR"), getuid()))
		return;
	speakers->socket = pw_loop_add_io(speakers->loop, rotation->fd, SPA_IO_IN,
					 false, rotation_ready, speakers);
	if (!speakers->socket) {
		perror("Watch display rotation");
		marble_rotation_close(rotation);
	}
}

int main(void)
{
	static const struct pw_registry_events registry_events = {
		.version = PW_VERSION_REGISTRY_EVENTS, .global = node_added, .global_remove = node_removed,
	};
	static const struct pw_core_events core_events = {
		.version = PW_VERSION_CORE_EVENTS, .error = core_error, .done = core_done,
	};
	struct speakers speakers = { .rotation.fd = -1 };
	struct spa_hook registry_listener, core_listener;
	struct pw_context *context;

	pw_init(NULL, NULL);
	speakers.main = pw_main_loop_new(NULL);
	if (!speakers.main)
		goto failed;
	speakers.loop = pw_main_loop_get_loop(speakers.main);
	if (!pw_loop_add_signal(speakers.loop, SIGTERM, stop, &speakers) ||
	    !pw_loop_add_signal(speakers.loop, SIGINT, stop, &speakers))
		goto failed;
	context = pw_context_new(speakers.loop, NULL, 0);
	if (!context || !(speakers.core = pw_context_connect(context, NULL, 0)))
		goto failed;
	pw_core_add_listener(speakers.core, &core_listener, &core_events, &speakers);
	speakers.registry = pw_core_get_registry(speakers.core, PW_VERSION_REGISTRY, 0);
	speakers.retry = pw_loop_add_timer(speakers.loop, connect_display, &speakers);
	if (!speakers.registry || !speakers.retry)
		goto failed;
	pw_registry_add_listener(speakers.registry, &registry_listener, &registry_events, &speakers);
	connect_display(&speakers, 0);
	pw_main_loop_run(speakers.main);
	return speakers.stopping ? 0 : 1;

failed:
	perror("Start PipeWire speaker rotation");
	return 1;
}
