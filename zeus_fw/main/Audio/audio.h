#pragma once
#include <stddef.h>
#include <stdint.h>

#define ZEUS_AUDIO_RATE 16000  // Hz, mono, 16-bit both directions

// Speaker: I2S0 TX -> PCM5101 (BCLK48 WS38 DOUT47). Mic: I2S1 RX (BCLK15 WS2 DIN39).
void audio_init(void);

// --- mic ---
typedef void (*audio_capture_cb)(const int16_t *pcm, size_t n);
// Start (cb != NULL) or stop (NULL) delivering mic chunks of 256 samples to `cb` from the mic task.
void audio_capture(audio_capture_cb cb);

// --- speaker ---
void audio_beep(int freq_hz, int ms, int volume);        // blocking sine beep, volume 0..100
void audio_play_feed(const uint8_t *pcm, size_t len);    // queue PCM s16le 16 kHz mono (blocks briefly if the queue is full)
void audio_play_end(void);                               // no more data for this utterance: playing() turns false once drained
void audio_play_flush(void);                             // drop queued audio now (barge-in)
int audio_playing(void);                                 // 1 from first fed byte until the queue has drained after audio_play_end()
uint32_t audio_play_ms(void);                             // ms of speech handed to the speaker since this utterance began
void audio_set_volume(int volume);                       // 0..100, applies to streamed speech
