#include "net.h"
#include <stdio.h>
#include <string.h>
#include "audio.h"
#include "cJSON.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_websocket_client.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "nvs_flash.h"
#include "secrets.h"

static const char *TAG = "net";
typedef struct {
    uint32_t ms;
    uint8_t shape;
} vis_t;
static QueueHandle_t q, vis_q;
static uint32_t last_vis_ms;
static esp_websocket_client_handle_t ws;

static void push(net_event_t e) { xQueueSend(q, &e, 0); }  // drop if full: UI is behind, better than blocking the WS task

static void on_text(const char *data, int len)
{
    cJSON *j = cJSON_ParseWithLength(data, len);
    const char *ty = j ? cJSON_GetStringValue(cJSON_GetObjectItem(j, "type")) : NULL;
    if (ty && !strcmp(ty, "audio_end")) {
        audio_play_end();  // ordered after the speech frames: same WS task
        push(NET_AUDIO_END);
    } else if (ty && !strcmp(ty, "milestone")) {
        push(NET_MILESTONE);
    } else if (ty && !strcmp(ty, "vis")) {
        cJSON *e;
        cJSON_ArrayForEach(e, cJSON_GetObjectItem(j, "e"))
        {
            vis_t v = {.ms = cJSON_GetArrayItem(e, 0)->valueint, .shape = cJSON_GetArrayItem(e, 1)->valueint};
            if (v.ms < last_vis_ms) xQueueReset(vis_q);  // a new utterance started: drop leftovers of the old one
            last_vis_ms = v.ms;
            xQueueSend(vis_q, &v, 0);
        }
    }
    cJSON_Delete(j);
}

static void ws_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_websocket_event_data_t *e = data;
    switch (id) {
    case WEBSOCKET_EVENT_CONNECTED: push(NET_UP); break;
    case WEBSOCKET_EVENT_DISCONNECTED: push(NET_DOWN); break;
    case WEBSOCKET_EVENT_DATA:
        if (e->op_code == 0x2) {  // binary: reply speech PCM, possibly fragmented across events
            audio_play_feed((const uint8_t *)e->data_ptr, e->data_len);
        } else if (e->op_code == 0x1 && e->payload_offset == 0 && e->data_len == e->payload_len) {  // unfragmented text only
            on_text(e->data_ptr, e->data_len);
        }
        break;
    default: break;
    }
}

static void start_ws(void)
{
    if (ws) return;
    esp_websocket_client_config_t cfg = {.uri = BRIDGE_URL, .reconnect_timeout_ms = 3000,
                                         .network_timeout_ms = 5000};
    ws = esp_websocket_client_init(&cfg);
    esp_websocket_register_events(ws, WEBSOCKET_EVENT_ANY, ws_event, NULL);
    esp_websocket_client_start(ws);
}

static void wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) esp_wifi_connect();
    else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        push(NET_DOWN);
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(TAG, "got IP, connecting to bridge");
        start_ws();
    }
}

void net_init(void)
{
    q = xQueueCreate(16, sizeof(net_event_t));
    vis_q = xQueueCreate(512, sizeof(vis_t));
    esp_err_t r = nvs_flash_init();
    if (r == ESP_ERR_NVS_NO_FREE_PAGES || r == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        r = nvs_flash_init();
    }
    ESP_ERROR_CHECK(r);
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t wic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wic));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event, NULL));
    wifi_config_t wc = {.sta = {.ssid = WIFI_SSID, .password = WIFI_PASS}};
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
}

static int send_type(const char *type)
{
    if (!ws || !esp_websocket_client_is_connected(ws)) return -1;
    char s[40];
    int n = snprintf(s, sizeof s, "{\"type\":\"%s\"}", type);
    return esp_websocket_client_send_text(ws, s, n, pdMS_TO_TICKS(2000)) < 0 ? -1 : 0;
}

int net_listen(void) { return send_type("listen"); }
int net_end(void) { return send_type("end"); }
int net_cancel(void) { return send_type("cancel"); }

void net_send_audio(const int16_t *pcm, size_t n)
{
    if (ws && esp_websocket_client_is_connected(ws))
        esp_websocket_client_send_bin(ws, (const char *)pcm, n * sizeof(int16_t), pdMS_TO_TICKS(500));
}

int net_poll(net_event_t *out) { return xQueueReceive(q, out, 0) == pdTRUE; }

int net_vis_next(uint32_t now_ms, int *shape)
{
    vis_t v;
    int got = 0;
    while (xQueuePeek(vis_q, &v, 0) == pdTRUE && v.ms <= now_ms) {
        xQueueReceive(vis_q, &v, 0);
        *shape = v.shape;
        got = 1;
    }
    return got;
}

void net_vis_clear(void)
{
    xQueueReset(vis_q);
    last_vis_ms = 0;
}
