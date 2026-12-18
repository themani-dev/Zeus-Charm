// Zeus firmware, step 5: avatar modes, no on-screen text.
//   select    agent chooser (only Zeus for now): tap to choose; swipe from idle to come back
//   idle      nothing happening: shuffles at random between the idle and waking clips
//   listen    finger held down: you are talking
//   work      request sent, Zeus is researching / working (looping)
//   speak     Zeus is talking: idle face + mouth overlay
//   milestone goal reached (reply flagged by the bridge): plays once after Zeus finishes speaking
// Motion (accelerometer): turning the board in your hand keeps the face upright, degree by degree; shake interrupts
// Zeus, or startles him when idle; screen face-down puts the display to sleep until you pick it up.
#include "Display_SPD2010.h"
#include "I2C_Driver.h"
#include "LVGL_Driver.h"
#include "TCA9554PWR.h"
#include "audio.h"
#include "imu.h"
#include "net.h"
#include "player.h"
#include "esp_log.h"
#include "esp_random.h"
#include <math.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lvgl.h"

static const char *TAG = "zeus";

typedef enum { S_SELECT, S_IDLE, S_LISTEN, S_WORK, S_SPEAK, S_MILESTONE } state_t;
static state_t state = S_SELECT;
static uint32_t press_at;
static int milestone_pending, asleep;

// Mouth size (width, height in px) for each shape sent by the bridge; see visemes() in bridge/voice.py.
static const uint8_t SHAPES[9][2] = {{26, 2}, {24, 22}, {28, 12}, {32, 6}, {16, 18}, {10, 10}, {24, 1}, {26, 4}, {26, 6}};
#define AUDIO_LAG_MS 70  // the speaker's DMA buffer plays this long after the samples are handed over

static void stop_speech(void)
{
    audio_play_flush();
    net_vis_clear();
}

static void play_idle(void) { player_play(esp_random() & 1 ? "idle" : "wake", 0); }

static void set_state(state_t s)
{
    state = s;
    switch (s) {
    case S_SELECT: player_play("modesel", 0); break;
    case S_IDLE: play_idle(); break;
    case S_LISTEN: player_play("listen", 1); break;
    case S_WORK: player_play("work", 1); break;
    case S_SPEAK: player_play("idle", 1); break;
    case S_MILESTONE:
        milestone_pending = 0;
        player_play("level", 0);
        break;
    }
}

// A turn is over (spoken or not): celebrate if the reply flagged a goal, otherwise rest.
static void finish_turn(void) { set_state(milestone_pending ? S_MILESTONE : S_IDLE); }

static void on_click(lv_event_t *e)
{
    if (state == S_SELECT) {  // only agent: Zeus
        ESP_LOGI(TAG, "agent selected: zeus");
        set_state(S_IDLE);
    }
}

static void on_press(lv_event_t *e)
{
    if (asleep || state == S_SELECT || state == S_LISTEN) return;
    if (state == S_WORK || state == S_SPEAK) {  // barge-in
        stop_speech();
        net_cancel();
    }
    if (net_listen() != 0) return;
    milestone_pending = 0;
    press_at = lv_tick_get();
    audio_capture(net_send_audio);
    set_state(S_LISTEN);
}

static void on_release(lv_event_t *e)
{
    if (state != S_LISTEN) return;
    audio_capture(NULL);
    if (lv_tick_elaps(press_at) < 500) {  // too short to be speech: treat as a tap
        net_cancel();
        set_state(S_IDLE);
        return;
    }
    net_end();
    set_state(S_WORK);
}

static void on_gesture(lv_event_t *e)
{
    if (state != S_IDLE && state != S_LISTEN) return;
    audio_capture(NULL);
    if (state == S_LISTEN) net_cancel();
    set_state(S_SELECT);
}

// Runs on the LVGL thread: drain bridge events, drive state, animate the mouth.
static void tick(lv_timer_t *t)
{
    net_event_t ev;
    while (net_poll(&ev)) {
        switch (ev) {
        case NET_UP:
            ESP_LOGI(TAG, "bridge connected");
            audio_beep(880, 120, 20);
            break;
        case NET_DOWN:
            audio_capture(NULL);
            stop_speech();
            if (state != S_SELECT && state != S_IDLE) set_state(S_IDLE);
            break;
        case NET_MILESTONE:
            milestone_pending = 1;
            break;
        case NET_AUDIO_END:  // bridge finished sending; if nothing is playing there was nothing to say
            if (state == S_WORK && !audio_playing()) finish_turn();
            break;
        }
    }

    if (state == S_WORK && audio_playing()) set_state(S_SPEAK);
    else if (state == S_IDLE && player_finished()) play_idle();
    else if (state == S_MILESTONE && player_finished()) set_state(S_IDLE);

    // Follow the board's rotation smoothly: ease towards it, ignore sub-degree sensor noise.
    static float shown_angle;
    float d = imu_angle() - shown_angle;
    d -= 360.0f * roundf(d / 360.0f);  // shortest way round
    if (fabsf(d) > 0.8f) shown_angle += 0.35f * d;
    player_set_angle(shown_angle);

    // Mouth: follow the bridge's shape timeline against the speaker clock, easing between shapes.
    static float mw, mh;
    static int shape;
    if (state == S_SPEAK && audio_playing()) {
        int shape_now, now_ms = (int)audio_play_ms() - AUDIO_LAG_MS;
        if (now_ms >= 0 && net_vis_next(now_ms, &shape_now)) shape = shape_now;
        mw += 0.5f * (SHAPES[shape][0] - mw);
        mh += 0.5f * (SHAPES[shape][1] - mh);
        player_set_mouth((int)lroundf(mw), (int)lroundf(mh));
    } else {
        player_set_mouth(0, 0);
        mw = SHAPES[0][0];
        mh = SHAPES[0][1];
        shape = 0;
    }

    if (state == S_SPEAK && !audio_playing()) finish_turn();

    if (imu_face_down() && !asleep) {  // screen towards the table: sleep
        asleep = 1;
        audio_capture(NULL);
        stop_speech();
        net_cancel();
        set_state(S_IDLE);
        Set_Backlight(0);
    } else if (!imu_face_down() && asleep) {
        asleep = 0;
        Set_Backlight(70);
        set_state(S_IDLE);
    }
    if (imu_shaken() && !asleep) {
        if (state == S_WORK || state == S_SPEAK) {  // shake = stop talking
            stop_speech();
            net_cancel();
            set_state(S_IDLE);
        } else if (state == S_IDLE) {
            player_play("wake", 0);  // startled
        }
    }
}

void app_main(void)
{
    I2C_Init();
    EXIO_Init();
    LCD_Init();
    LVGL_Init();
    lv_obj_set_style_bg_color(lv_scr_act(), lv_color_hex(0x000000), 0);
    lv_obj_clear_flag(lv_scr_act(), LV_OBJ_FLAG_SCROLLABLE);  // the 416 px picture is wider than the 412 px panel
    player_init(lv_scr_act());

    lv_obj_add_event_cb(lv_scr_act(), on_press, LV_EVENT_PRESSED, NULL);
    lv_obj_add_event_cb(lv_scr_act(), on_release, LV_EVENT_RELEASED, NULL);
    lv_obj_add_event_cb(lv_scr_act(), on_release, LV_EVENT_PRESS_LOST, NULL);
    lv_obj_add_event_cb(lv_scr_act(), on_click, LV_EVENT_CLICKED, NULL);
    lv_obj_add_event_cb(lv_scr_act(), on_gesture, LV_EVENT_GESTURE, NULL);
    lv_timer_create(tick, 40, NULL);

    audio_init();
    audio_set_volume(60);
    imu_init();
    net_init();
    set_state(S_SELECT);

    while (1) {
        vTaskDelay(pdMS_TO_TICKS(10));
        lv_timer_handler();
    }
}
