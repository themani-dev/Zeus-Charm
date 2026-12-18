#pragma once
#include <stddef.h>
#include <stdint.h>

// Events from the bridge, delivered via net_poll() on the caller's (LVGL) thread.
typedef enum { NET_UP, NET_DOWN, NET_AUDIO_END, NET_MILESTONE } net_event_t;

void net_init(void);               // Wi-Fi STA + WebSocket client (auto reconnect)
int net_poll(net_event_t *out);    // non-blocking; returns 1 and fills `out` if an event is waiting

// Hold-to-talk: net_listen(), then net_send_audio() per mic chunk, then net_end() (or net_cancel()).
// Reply speech arrives as binary frames and is fed straight into the audio queue.
int net_listen(void);
void net_send_audio(const int16_t *pcm, size_t n);
int net_end(void);
int net_cancel(void);

// Mouth shapes from the bridge: timed against audio_play_ms(). Returns 1 and the latest shape due at `now_ms`, else 0.
int net_vis_next(uint32_t now_ms, int *shape);
void net_vis_clear(void);
