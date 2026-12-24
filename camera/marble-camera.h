/* SPDX-License-Identifier: MIT */
#pragma once

#define ROTATION_SOCKET "marble-camera/rotation"

char *marble_camera_sensor_path(const char *device);
int marble_camera_main(int argc, char **argv);
int marble_camera_rotation_main(void);
