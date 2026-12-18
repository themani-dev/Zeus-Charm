#include "audio.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "driver/i2s_std.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

static const char *TAG = "audio";
static i2s_chan_handle_t tx, rx;
static volatile int volume = 50;
static volatile uint32_t played;  // samples written to the speaker since the utterance began
static volatile audio_capture_cb capture_cb;
static StreamBufferHandle_t sb;
static volatile int playing, end_marked, flush_req;

#define MIC_CHUNK 256  // samples per read = 16 ms at 16 kHz
#define PLAY_CHUNK 1024  // bytes per I2S write = 32 ms
#define SB_BYTES (96 * 1024)  // 3 s of speech, in PSRAM

static void mic_task(void *arg)
{
    int32_t *raw = malloc(MIC_CHUNK * sizeof(int32_t));
    int16_t *pcm = malloc(MIC_CHUNK * sizeof(int16_t));
    while (1) {
        size_t n = 0;
        if (i2s_channel_read(rx, raw, MIC_CHUNK * sizeof(int32_t), &n, portMAX_DELAY) != ESP_OK) continue;
        int cnt = n / sizeof(int32_t);
        for (int i = 0; i < cnt; i++) {
            int32_t s = raw[i] >> 14;  // ~18 significant bits in the 32-bit slot (as in Waveshare demo)
            pcm[i] = s > 32767 ? 32767 : s < -32768 ? -32768 : (int16_t)s;
        }
        audio_capture_cb cb = capture_cb;
        if (cb) cb(pcm, cnt);
    }
}

static void play_task(void *arg)
{
    uint8_t buf[PLAY_CHUNK + 1];
    int carry = 0;  // odd byte left over from the previous read
    while (1) {
        if (flush_req) {
            while (xStreamBufferReceive(sb, buf, PLAY_CHUNK, 0) > 0) {}
            carry = 0;
            playing = end_marked = flush_req = 0;
            played = 0;
        }
        size_t n = xStreamBufferReceive(sb, buf + carry, PLAY_CHUNK - carry, pdMS_TO_TICKS(20));
        if (n == 0) {
            if (end_marked && playing) playing = end_marked = 0;  // drained
            continue;
        }
        n += carry;
        carry = n & 1;
        size_t even = n - carry;
        int16_t *s = (int16_t *)buf;
        for (size_t i = 0; i < even / 2; i++) s[i] = (int16_t)(s[i] * volume / 100);
        size_t w;
        i2s_channel_write(tx, buf, even, &w, portMAX_DELAY);
        played += even / 2;
        if (carry) buf[0] = buf[even];
    }
}

void audio_init(void)
{
    i2s_chan_config_t tx_cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    tx_cc.auto_clear = true;
    ESP_ERROR_CHECK(i2s_new_channel(&tx_cc, &tx, NULL));
    i2s_std_config_t tx_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(ZEUS_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = GPIO_NUM_48, .ws = GPIO_NUM_38,
                     .dout = GPIO_NUM_47, .din = I2S_GPIO_UNUSED},
    };
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(tx, &tx_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(tx));

    i2s_chan_config_t rx_cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_1, I2S_ROLE_MASTER);
    ESP_ERROR_CHECK(i2s_new_channel(&rx_cc, NULL, &rx));
    i2s_std_config_t rx_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(ZEUS_AUDIO_RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_32BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {.mclk = I2S_GPIO_UNUSED, .bclk = GPIO_NUM_15, .ws = GPIO_NUM_2,
                     .dout = I2S_GPIO_UNUSED, .din = GPIO_NUM_39},
    };
    rx_cfg.slot_cfg.slot_mask = I2S_STD_SLOT_RIGHT;  // same as Waveshare demo
    ESP_ERROR_CHECK(i2s_channel_init_std_mode(rx, &rx_cfg));
    ESP_ERROR_CHECK(i2s_channel_enable(rx));

    sb = xStreamBufferCreateWithCaps(SB_BYTES, 1, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(sb ? ESP_OK : ESP_ERR_NO_MEM);
    xTaskCreate(mic_task, "mic", 4096, NULL, 5, NULL);
    xTaskCreate(play_task, "play", 4096, NULL, 5, NULL);
    ESP_LOGI(TAG, "speaker + mic up @ %d Hz", ZEUS_AUDIO_RATE);
}

void audio_capture(audio_capture_cb cb) { capture_cb = cb; }

void audio_beep(int freq_hz, int ms, int vol)
{
    int total = ZEUS_AUDIO_RATE * ms / 1000;
    int16_t buf[256];
    float amp = 32767.0f * vol / 100.0f;
    for (int pos = 0; pos < total;) {
        int n = total - pos < 256 ? total - pos : 256;
        for (int i = 0; i < n; i++)
            buf[i] = (int16_t)(amp * sinf(2.0f * (float)M_PI * freq_hz * (pos + i) / ZEUS_AUDIO_RATE));
        size_t w;
        i2s_channel_write(tx, buf, n * sizeof(int16_t), &w, portMAX_DELAY);
        pos += n;
    }
}

void audio_play_feed(const uint8_t *pcm, size_t len)
{
    if (flush_req) return;  // dropping everything until the play task has flushed
    if (!playing) played = 0;
    playing = 1;
    end_marked = 0;
    size_t off = 0;
    while (off < len && !flush_req) {
        off += xStreamBufferSend(sb, pcm + off, len - off, pdMS_TO_TICKS(500));
    }
}

void audio_play_end(void) { if (playing) end_marked = 1; }
void audio_play_flush(void) { flush_req = 1; }
int audio_playing(void) { return playing; }
uint32_t audio_play_ms(void) { return played / (ZEUS_AUDIO_RATE / 1000); }
void audio_set_volume(int v) { volume = v < 0 ? 0 : v > 100 ? 100 : v; }
