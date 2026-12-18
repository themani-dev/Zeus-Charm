#pragma once
#include "lvgl.h"

#define ZEUS_FRAME 416  // square frame; the 412 px round panel clips 2 px per side

// mmap the `media` partition and create a full-screen canvas on `parent`.
void player_init(lv_obj_t *parent);
// Start clip `name` ("modesel", "idle", "listen", "wake", "work", "level"). loop=0 plays once, then holds the last frame.
// Returns 0 on success, -1 if the clip is unknown.
int player_play(const char *name, int loop);
// Non-zero once a non-looping clip has shown its last frame (stills count immediately).
int player_finished(void);
// Turn the picture counter-clockwise by `deg` degrees (any angle; 0 costs nothing).
void player_set_angle(float deg);
// Draw a mouth `w` x `h` pixels on the face, turning with the picture; w = 0 hides it.
void player_set_mouth(int w, int h);
