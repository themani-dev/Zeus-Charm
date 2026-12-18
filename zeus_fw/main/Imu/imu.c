#include "imu.h"
#include <math.h>
#include "QMI8658.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static volatile int shaken, face_down;
static volatile float angle;

#define PERIOD_MS 20
#define FACE_DOWN_G (-0.8f)       // az below this = screen facing the table (az > 0 when the screen faces up)
#define SHAKE_DEV_G 0.8f          // |a| deviating this far from 1 g counts as a spike
#define SHAKE_SPIKES 3            // this many spikes within SHAKE_WINDOW_MS = a shake
#define SHAKE_WINDOW_MS 700
#define SHAKE_COOLDOWN_MS 1500
#define THETA_UP 90.0f            // measured with the board held upright
#define FLAT_G 0.5f               // in-plane gravity below this = lying flat: no orientation information

static float wrap180(float d)
{
    while (d > 180) d -= 360;
    while (d < -180) d += 360;
    return d;
}

static void imu_task(void *arg)
{
    float fx = 0, fy = 0;
    int64_t spikes[SHAKE_SPIKES] = {0}, last_shake = 0, down_since = 0;
    int si = 0;
    while (1) {
        vTaskDelay(pdMS_TO_TICKS(PERIOD_MS));
        getAccelerometer();
        float ax = Accel.x, ay = Accel.y, az = Accel.z;
        int64_t now = esp_timer_get_time() / 1000;

        // Rotation, calibrated on this board: theta = atan2(ax, ay) reads THETA_UP when Zeus is upright and gains
        // one degree per degree the device is turned clockwise.
        fx += 0.3f * (ax - fx);
        fy += 0.3f * (ay - fy);
        if (hypotf(fx, fy) > FLAT_G) angle = wrap180(atan2f(fx, fy) * 180.0f / (float)M_PI - THETA_UP);

        if (fabsf(sqrtf(ax * ax + ay * ay + az * az) - 1.0f) > SHAKE_DEV_G) {
            spikes[si++ % SHAKE_SPIKES] = now;
            if (now - last_shake > SHAKE_COOLDOWN_MS && spikes[si % SHAKE_SPIKES] > 0 &&
                now - spikes[si % SHAKE_SPIKES] < SHAKE_WINDOW_MS) {
                shaken = 1;
                last_shake = now;
            }
        }

        if (az < FACE_DOWN_G) {
            if (!down_since) down_since = now;
            face_down = now - down_since > 1500;
        } else {
            down_since = 0;
            face_down = 0;
        }
    }
}

void imu_init(void)
{
    QMI8658_Init();
    xTaskCreate(imu_task, "imu", 3072, NULL, 4, NULL);
}

float imu_angle(void) { return angle; }
int imu_shaken(void)
{
    int s = shaken;
    shaken = 0;
    return s;
}
int imu_face_down(void) { return face_down; }
