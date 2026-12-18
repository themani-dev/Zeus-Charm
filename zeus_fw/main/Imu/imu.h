#pragma once

// Accelerometer (QMI8658) interactions, sampled at 50 Hz in its own task. Thread-safe getters.
void imu_init(void);
// Degrees the device has been turned clockwise in your hand from upright, -180..180; holds its last value when lying flat.
float imu_angle(void);
int imu_shaken(void);     // 1 once per shake (read clears it)
int imu_face_down(void);  // 1 while the screen has faced down for 1.5 s
