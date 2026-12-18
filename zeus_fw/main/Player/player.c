// Plays clips packed by tools/pack_media.py: baseline JPEG frames read straight from mmapped flash.
// Each frame is decoded into `fb`; the picture shown is `fb` itself, or `fb2` when it needs turning or a mouth.
#include "player.h"
#include <math.h>
#include <string.h>
#include "esp_check.h"
#include "esp_heap_caps.h"
#include "esp_jpeg_dec.h"
#include "esp_log.h"
#include "esp_partition.h"

static const char *TAG = "player";

typedef struct {
    char name[16];
    uint32_t nframes, fps, index_off;
} clip_t;
typedef struct {
    uint32_t off, size;
} frame_t;

#define N ZEUS_FRAME
#define CENTRE (N * 0.5f - 0.5f)  // 207.5: centre in pixel-index coordinates
#define RADIUS 206                // visible circle; rotation only fills this, the rest of fb2 stays black
#define TILE 16                   // rotate in 16x16 tiles so source reads stay in the CPU cache
#define MIN_ANGLE 0.3f            // below this the picture counts as upright

// Mouth on the frontal idle face: offset from the picture centre, and its look (RGB565 byte-swapped, like the frames).
#define MOUTH_DX 0
#define MOUTH_DY 42
#define MOUTH_FILL __builtin_bswap16(0x1842)    // 0x1A0A00
#define MOUTH_EDGE __builtin_bswap16(0x6A43)    // 0x6B4A1A

static const uint8_t *pack;
static uint32_t nclips;
static lv_obj_t *canvas;
static uint16_t *fb, *fb2, *shown;
static lv_timer_t *timer;
static const clip_t *cur;
static uint32_t idx;
static int looping, finished, dirty, mouth_w, mouth_h;
static float angle;

static const clip_t *clip_at(uint32_t i) { return (const clip_t *)(pack + 8 + i * sizeof(clip_t)); }

static int decode(const uint8_t *jpg, uint32_t len)
{
    jpeg_dec_config_t cfg = DEFAULT_JPEG_DEC_CONFIG();
    cfg.output_type = JPEG_PIXEL_FORMAT_RGB565_BE;
    jpeg_dec_handle_t dec = NULL;
    if (jpeg_dec_open(&cfg, &dec) != JPEG_ERR_OK) return -1;
    jpeg_dec_io_t io = {.inbuf = (uint8_t *)jpg, .inbuf_len = (int)len, .outbuf = (uint8_t *)fb};
    jpeg_dec_header_info_t info;
    int ok = jpeg_dec_parse_header(dec, &io, &info) == JPEG_ERR_OK &&
             info.width == N && info.height == N &&
             jpeg_dec_process(dec, &io) == JPEG_ERR_OK;
    jpeg_dec_close(dec);
    return ok ? 0 : -1;
}

// dst = src turned counter-clockwise by `deg` about the centre (nearest neighbour, circle only).
static void rotate(uint16_t *dst, const uint16_t *src, float deg)
{
    float r = deg * (float)M_PI / 180.0f, cs = cosf(r), sn = sinf(r);
    int c = (int)lroundf(cs * 65536), s = (int)lroundf(sn * 65536);
    for (int ty = 0; ty < N; ty += TILE) {
        for (int tx = 0; tx < N; tx += TILE) {
            for (int y = ty; y < ty + TILE; y++) {
                float fy = y - CENTRE, span2 = RADIUS * RADIUS - fy * fy;
                if (span2 < 0) continue;
                int half = (int)sqrtf(span2);
                int x0 = (int)(CENTRE - half) > tx ? (int)(CENTRE - half) : tx;
                int x1 = (int)(CENTRE + half) < tx + TILE - 1 ? (int)(CENTRE + half) : tx + TILE - 1;
                if (x0 > x1) continue;
                float fx = x0 - CENTRE;  // source = destination turned back by deg, in Q16 fixed point
                int u = (int)((fx * cs - fy * sn + CENTRE + 0.5f) * 65536);
                int v = (int)((fx * sn + fy * cs + CENTRE + 0.5f) * 65536);
                uint16_t *d = dst + y * N;
                for (int x = x0; x <= x1; x++, u += c, v += s) d[x] = src[(v >> 16) * N + (u >> 16)];
            }
        }
    }
}

// Ellipse `w` wide and `h` tall at its place on the face, turned with the picture.
static void draw_mouth(uint16_t *dst, float deg, int w, int h)
{
    float r = deg * (float)M_PI / 180.0f, cs = cosf(r), sn = sinf(r);
    float mx = CENTRE + MOUTH_DX * cs + MOUTH_DY * sn, my = CENTRE - MOUTH_DX * sn + MOUTH_DY * cs;
    float a = w / 2.0f, b = h / 2.0f + 0.7f;
    for (int y = (int)(my - a - 2); y <= (int)(my + a + 2); y++) {
        for (int x = (int)(mx - a - 2); x <= (int)(mx + a + 2); x++) {
            if (x < 0 || y < 0 || x >= N || y >= N) continue;
            float dx = x - mx, dy = y - my, u = dx * cs - dy * sn, v = dx * sn + dy * cs;
            float e = u * u / (a * a) + v * v / (b * b);
            if (e <= 1) dst[y * N + x] = e <= 0.75f ? MOUTH_FILL : MOUTH_EDGE;
        }
    }
}

static void present(void)
{
    dirty = 0;
    int turned = fabsf(angle) >= MIN_ANGLE;
    uint16_t *show = fb;
    if (turned || mouth_w) {
        if (turned) rotate(fb2, fb, angle);
        else memcpy(fb2, fb, N * N * 2);
        if (mouth_w) draw_mouth(fb2, angle, mouth_w, mouth_h);
        show = fb2;
    }
    if (show != shown) {
        lv_canvas_set_buffer(canvas, show, N, N, LV_IMG_CF_TRUE_COLOR);
        shown = show;
    }
    lv_obj_invalidate(canvas);
}

static void present_tick(lv_timer_t *t) { if (dirty) present(); }

static void tick(lv_timer_t *t)
{
    if (!cur) return;
    const frame_t *f = (const frame_t *)(pack + cur->index_off) + idx;
    if (decode(pack + f->off, f->size) != 0) {
        ESP_LOGE(TAG, "decode failed: %s frame %u", cur->name, (unsigned)idx);
        lv_timer_pause(t);
        return;
    }
    dirty = 1;
    if (++idx >= cur->nframes) {
        if (looping) idx = 0;
        else {
            lv_timer_pause(t);  // hold last frame
            idx = cur->nframes - 1;
            finished = 1;
        }
    }
    if (cur->fps == 0) {  // still image
        lv_timer_pause(t);
        finished = 1;
    }
}

void player_init(lv_obj_t *parent)
{
    const esp_partition_t *part =
        esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "media");
    ESP_ERROR_CHECK(part ? ESP_OK : ESP_ERR_NOT_FOUND);
    esp_partition_mmap_handle_t h;
    const void *p;
    ESP_ERROR_CHECK(esp_partition_mmap(part, 0, part->size, ESP_PARTITION_MMAP_DATA, &p, &h));
    pack = p;
    if (memcmp(pack, "ZPK1", 4) != 0) {
        ESP_LOGE(TAG, "media partition has no ZPK1 pack: flash media.bin");
        return;
    }
    nclips = *(const uint32_t *)(pack + 4);
    fb = heap_caps_aligned_alloc(16, N * N * 2, MALLOC_CAP_SPIRAM);
    fb2 = heap_caps_aligned_alloc(16, N * N * 2, MALLOC_CAP_SPIRAM);
    ESP_ERROR_CHECK(fb && fb2 ? ESP_OK : ESP_ERR_NO_MEM);
    memset(fb, 0, N * N * 2);
    memset(fb2, 0, N * N * 2);  // black outside the circle, which rotate() never touches
    canvas = lv_canvas_create(parent);
    lv_canvas_set_buffer(canvas, fb, N, N, LV_IMG_CF_TRUE_COLOR);
    shown = fb;
    lv_obj_center(canvas);
    timer = lv_timer_create(tick, 83, NULL);
    lv_timer_pause(timer);
    lv_timer_create(present_tick, 25, NULL);
    ESP_LOGI(TAG, "pack ok: %u clips", (unsigned)nclips);
}

int player_play(const char *name, int loop)
{
    for (uint32_t i = 0; i < nclips; i++) {
        if (strncmp(clip_at(i)->name, name, 16) == 0) {
            cur = clip_at(i);
            idx = 0;
            looping = loop;
            finished = 0;
            lv_timer_set_period(timer, cur->fps ? 1000 / cur->fps : 50);
            lv_timer_resume(timer);
            lv_timer_ready(timer);  // draw first frame now
            return 0;
        }
    }
    return -1;
}

int player_finished(void) { return finished; }

void player_set_angle(float deg)
{
    if (fabsf(deg - angle) >= MIN_ANGLE) {
        angle = deg;
        dirty = 1;
    }
}

void player_set_mouth(int w, int h)
{
    if (w != mouth_w || h != mouth_h) {
        mouth_w = w;
        mouth_h = h;
        dirty = 1;
    }
}
