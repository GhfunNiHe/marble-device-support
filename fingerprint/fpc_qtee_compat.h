/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "object.h"

typedef Object IClientEnv;
typedef Object IQSEEComCompat;
typedef Object IQSEEComCompatAppLoader;

static inline int32_t
fpc_client_env_open(IClientEnv self, uint32_t uid, Object *object)
{
	ObjectArg args[] = {
		{ .b = { &uid, sizeof(uid) } },
		{ .o = Object_NULL },
	};
	int32_t ret = Object_invoke(self, 0, args,
				    ObjectCounts_pack(1, 0, 0, 1));

	*object = args[1].o;
	return ret;
}

static inline int32_t
fpc_qsee_load_from_region(IQSEEComCompatAppLoader self, Object region,
			  const void *name, size_t name_size,
			  IQSEEComCompat *application)
{
	ObjectArg args[] = {
		{ .bi = { name, name_size } },
		{ .o = region },
		{ .o = Object_NULL },
	};
	int32_t ret = Object_invoke(self, 0, args,
				    ObjectCounts_pack(1, 0, 1, 1));

	*application = args[2].o;
	return ret;
}

static inline int32_t
fpc_qsee_load_from_buffer(IQSEEComCompatAppLoader self,
			  const void *image, size_t image_size,
			  const void *name, size_t name_size,
			  void *dist_name, size_t dist_name_size,
			  size_t *dist_name_out,
			  IQSEEComCompat *application)
{
	ObjectArg args[] = {
		{ .bi = { image, image_size } },
		{ .bi = { name, name_size } },
		{ .b = { dist_name, dist_name_size } },
		{ .o = Object_NULL },
	};
	int32_t ret = Object_invoke(self, 1, args,
				    ObjectCounts_pack(2, 1, 0, 1));

	*dist_name_out = args[2].b.size;
	*application = args[3].o;
	return ret;
}

static inline int32_t
fpc_qsee_lookup(IQSEEComCompatAppLoader self,
		const void *name, size_t name_size,
		IQSEEComCompat *application, uint32_t *architecture)
{
	ObjectArg args[] = {
		{ .bi = { name, name_size } },
		{ .b = { architecture, sizeof(*architecture) } },
		{ .o = Object_NULL },
	};
	int32_t ret = Object_invoke(self, 2, args,
				    ObjectCounts_pack(1, 1, 0, 1));

	*application = args[2].o;
	return ret;
}

static inline int32_t
fpc_qsee_send_request(IQSEEComCompat self,
		      const void *request_in, size_t request_in_size,
		      const void *response_in, size_t response_in_size,
		      void *request_out, size_t request_out_size,
		      size_t *request_out_size_out,
		      void *response_out, size_t response_out_size,
		      size_t *response_out_size_out,
		      const uint32_t *offsets, size_t offset_count,
		      uint32_t is_64_bit, Object memory_1, Object memory_2,
		      Object memory_3, Object memory_4)
{
	ObjectArg args[] = {
		{ .bi = { request_in, request_in_size } },
		{ .bi = { response_in, response_in_size } },
		{ .bi = { offsets, offset_count * sizeof(*offsets) } },
		{ .b = { &is_64_bit, sizeof(is_64_bit) } },
		{ .b = { request_out, request_out_size } },
		{ .b = { response_out, response_out_size } },
		{ .o = memory_1 },
		{ .o = memory_2 },
		{ .o = memory_3 },
		{ .o = memory_4 },
	};
	int32_t ret = Object_invoke(self, 0, args,
				    ObjectCounts_pack(4, 2, 4, 0));

	*request_out_size_out = args[4].b.size;
	*response_out_size_out = args[5].b.size;
	return ret;
}
