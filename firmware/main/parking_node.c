/*
 * Parking node — ESP32-CAM: camera + on-board detection + WiFi + HTTP server.
 *
 *    GET /snapshot  -> a JPEG of what the detector sees (320x240, gray)
 *    GET /aim       -> the same, with the spot rectangles drawn, to aim the camera
 *    GET /state     -> "FREE" / "OCCUPIED" / "UNKNOWN"
 *    GET /stats     -> scores, timing and stack numbers, as JSON
 *
 * The detection itself lives in pipeline.c (tasks) and spot_detect.c (maths).
 * bot.c answers the same question on Telegram, from outside the home network.
 *
 * WiFi credentials live in wifi_secrets.h (git-ignored). On a fresh clone:
 * copy wifi_secrets.h.example -> wifi_secrets.h and fill in your network.
 *
 * The VL53L1X distance sensor cannot reach the street, so it is off by default.
 * Set USE_TOF to 1 to try it on the desk: SDA=GPIO13, SCL=GPIO14.
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "nvs_flash.h"
#include "esp_http_server.h"
#include "esp_camera.h"
#include "img_converters.h"
#include "bot.h"
#include "pipeline.h"
#include "wifi_secrets.h"    /* defines WIFI_SSID / WIFI_PASS (git-ignored) */

/* ---------------- CONFIG ---------------- */
#define USE_TOF 0
#if USE_TOF
#include "vl53l1x.h"
#endif

/* Reconnect delay doubles from MIN up to MAX, and never gives up: the node is
 * unattended, so it has to survive a router reboot on its own. */
#define WIFI_RETRY_MIN_MS  500
#define WIFI_RETRY_MAX_MS  30000

/* ToF (VL53L1X) on the ESP32-CAM lower header. 100kHz = breadboard-safe. */
#define TOF_SDA_GPIO   13
#define TOF_SCL_GPIO   14
#define TOF_BUS_HZ     100000

#define TOF_SAMPLE_MS  500

/* ESP32-CAM pin map */
#define CAM_PWDN   32
#define CAM_RESET  -1
#define CAM_XCLK    0
#define CAM_SIOD   26
#define CAM_SIOC   27
#define CAM_D7     35
#define CAM_D6     34
#define CAM_D5     39
#define CAM_D4     36
#define CAM_D3     21
#define CAM_D2     19
#define CAM_D1     18
#define CAM_D0      5
#define CAM_VSYNC  25
#define CAM_HREF   23
#define CAM_PCLK   22

static const char *TAG = "park-node";

/* ---------------- WiFi (station) ---------------- */
static EventGroupHandle_t s_wifi_events;
#define WIFI_CONNECTED_BIT BIT0
static esp_timer_handle_t s_reconnect_timer;
static uint32_t s_retry_ms = WIFI_RETRY_MIN_MS;

static void wifi_reconnect_cb(void *arg)
{
    esp_wifi_connect();
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        /* connect is kicked off manually after the diagnostic scan */
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = (wifi_event_sta_disconnected_t *)data;
        ESP_LOGW(TAG, "WiFi down, reason=%d; retry in %u ms", d->reason, (unsigned)s_retry_ms);
        /* a timer, not a delay: this handler runs on the shared event loop */
        esp_timer_start_once(s_reconnect_timer, (uint64_t)s_retry_ms * 1000);
        s_retry_ms = (s_retry_ms * 2 > WIFI_RETRY_MAX_MS) ? WIFI_RETRY_MAX_MS : s_retry_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *evt = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "got IP: " IPSTR "  -> http://" IPSTR "/snapshot",
                 IP2STR(&evt->ip_info.ip), IP2STR(&evt->ip_info.ip));
        s_retry_ms = WIFI_RETRY_MIN_MS;
        xEventGroupSetBits(s_wifi_events, WIFI_CONNECTED_BIT);
    }
}

/* Diagnostic: list every access point the ESP can currently see. */
static void wifi_scan_dump(void)
{
    wifi_scan_config_t scan = { .show_hidden = true };
    ESP_LOGI(TAG, "scanning for networks...");
    if (esp_wifi_scan_start(&scan, true) != ESP_OK) {
        ESP_LOGW(TAG, "scan failed");
        return;
    }
    uint16_t n = 0;
    esp_wifi_scan_get_ap_num(&n);
    if (n == 0) {
        ESP_LOGW(TAG, "scan saw 0 APs (antenna / range / power issue?)");
        return;
    }
    wifi_ap_record_t *recs = calloc(n, sizeof(wifi_ap_record_t));
    esp_wifi_scan_get_ap_records(&n, recs);
    ESP_LOGI(TAG, "found %d AP(s):", n);
    for (int i = 0; i < n; i++) {
        ESP_LOGI(TAG, "   ch%2d  rssi %4d  \"%s\"",
                 recs[i].primary, recs[i].rssi, (char *)recs[i].ssid);
    }
    free(recs);
}

static void wifi_init_sta(void)
{
    s_wifi_events = xEventGroupCreate();
    const esp_timer_create_args_t reconnect = {
        .callback = wifi_reconnect_cb, .name = "wifi_reconnect",
    };
    ESP_ERROR_CHECK(esp_timer_create(&reconnect, &s_reconnect_timer));
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, wifi_event_handler, NULL));

    wifi_config_t wc = {
        .sta = { .ssid = WIFI_SSID, .password = WIFI_PASS },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    /* Israel allows 2.4GHz channels 1-13; the default 'world' region only
       scans 1-11, so an AP on ch 12/13 shows up as reason=201 NO_AP_FOUND. */
    ESP_ERROR_CHECK(esp_wifi_set_country_code("IL", true));
    ESP_ERROR_CHECK(esp_wifi_start());

    wifi_scan_dump();        /* show what's actually on the air */
    esp_wifi_connect();      /* now try to join WIFI_SSID */

    /* block until the first connection; the event handler keeps retrying */
    xEventGroupWaitBits(s_wifi_events, WIFI_CONNECTED_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
}

/* ---------------- Camera ---------------- */
static bool camera_init(void)
{
    camera_config_t config = {
        .pin_pwdn = CAM_PWDN, .pin_reset = CAM_RESET, .pin_xclk = CAM_XCLK,
        .pin_sccb_sda = CAM_SIOD, .pin_sccb_scl = CAM_SIOC,
        .pin_d7 = CAM_D7, .pin_d6 = CAM_D6, .pin_d5 = CAM_D5, .pin_d4 = CAM_D4,
        .pin_d3 = CAM_D3, .pin_d2 = CAM_D2, .pin_d1 = CAM_D1, .pin_d0 = CAM_D0,
        .pin_vsync = CAM_VSYNC, .pin_href = CAM_HREF, .pin_pclk = CAM_PCLK,
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_0, .ledc_channel = LEDC_CHANNEL_0,
        .pixel_format = PIXFORMAT_GRAYSCALE, .frame_size = FRAMESIZE_QVGA,
        /* four buffers: being filled, waiting in the queue, in detection, and
           in /snapshot. GRAB_LATEST keeps replacing the oldest unread frame, so
           a frame is a few frames old at most, never hours. */
        .fb_count = 4,
        .fb_location = CAMERA_FB_IN_PSRAM, .grab_mode = CAMERA_GRAB_LATEST,
    };
    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) { ESP_LOGE(TAG, "camera init failed: 0x%x", err); return false; }
    return true;
}

#if USE_TOF
/* ---------------- ToF distance sensor (VL53L1X), desk exercise ---------------- */
static vl53l1x_i2c_handle_t    g_i2c;
static vl53l1x_handle_t        g_sensor;
static vl53l1x_device_handle_t g_dev;

static bool tof_init(void)
{
    /* The *_INIT constants are const objects, so we copy them into our globals
       at runtime (can't use them as static initializers in C), then override. */
    g_i2c = VL53L1X_I2C_INIT;
    g_i2c.i2c_port = I2C_NUM_0;
    g_i2c.sda_gpio = TOF_SDA_GPIO;
    g_i2c.scl_gpio = TOF_SCL_GPIO;

    g_sensor = VL53L1X_INIT;
    g_sensor.i2c_handle = &g_i2c;
    if (!vl53l1x_init(&g_sensor)) { ESP_LOGE(TAG, "ToF i2c init failed"); return false; }

    g_dev = VL53L1X_DEVICE_INIT;
    g_dev.vl53l1x_handle = &g_sensor;
    g_dev.i2c_address    = VL53L1X_DEFAULT_I2C_ADDRESS;   /* 0x29 */
    g_dev.scl_speed_hz   = TOF_BUS_HZ;
    if (!vl53l1x_add_device(&g_dev)) { ESP_LOGE(TAG, "ToF add device failed"); return false; }

    ESP_LOGI(TAG, "ToF ready (SDA=%d SCL=%d @ %d Hz)", TOF_SDA_GPIO, TOF_SCL_GPIO, TOF_BUS_HZ);
    return true;
}

static void tof_task(void *arg)
{
    for (;;) {
        ESP_LOGI(TAG, "ToF: %u mm", (unsigned)vl53l1x_get_mm(&g_dev));
        vTaskDelay(pdMS_TO_TICKS(TOF_SAMPLE_MS));
    }
}
#endif

/* ---------------- HTTP handlers ---------------- */
/* Also serves /aim, where user_ctx is not NULL. */
static esp_err_t snapshot_handler(httpd_req_t *req)
{
    camera_fb_t *fb = esp_camera_fb_get();
    if (!fb) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    if (req->user_ctx) pipeline_draw_spots(fb->buf, fb->width);
    uint8_t *jpg = NULL;
    size_t len = 0;
    bool ok = frame2jpg(fb, 80, &jpg, &len);   /* allocates jpg */
    esp_camera_fb_return(fb);                  /* before the slow network send */
    if (!ok) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=spot.jpg");
    esp_err_t res = httpd_resp_send(req, (const char *)jpg, len);
    free(jpg);
    return res;
}

static esp_err_t state_handler(httpd_req_t *req)
{
    pipeline_status_t st;
    pipeline_get_status(&st);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, spot_state_name(pipeline_overall(&st)), HTTPD_RESP_USE_STRLEN);
}

static esp_err_t stats_handler(httpd_req_t *req)
{
    pipeline_status_t st;
    pipeline_get_status(&st);

    char buf[768];
    int n = snprintf(buf, sizeof buf,
        "{\"age_ms\":%lld,\"dropped\":%u,\"light\":%u,\"mode\":\"%s\",\n"
        " \"period_us\":{\"n\":%u,\"min\":%lld,\"mean\":%lld,\"max\":%lld},\n"
        " \"work_us\":{\"n\":%u,\"min\":%lld,\"mean\":%lld,\"max\":%lld},\n"
        " \"stack_free\":{\"capture\":%u,\"detect\":%u},\n \"spots\":[",
        st.updated_us ? (long long)((esp_timer_get_time() - st.updated_us) / 1000) : -1LL,
        (unsigned)st.dropped, (unsigned)st.light, light_name(st.mode),
        (unsigned)st.period.n, (long long)st.period.min_us,
        (long long)timing_mean(&st.period), (long long)st.period.max_us,
        (unsigned)st.work.n, (long long)st.work.min_us,
        (long long)timing_mean(&st.work), (long long)st.work.max_us,
        (unsigned)st.capture_stack_free, (unsigned)st.detect_stack_free);
    for (int i = 0; i < NUM_SPOTS && n < (int)sizeof buf; i++) {
        n += snprintf(buf + n, sizeof buf - n, "%s{\"state\":\"%s\",\"score\":%u,\"gap\":%u}",
                      i ? "," : "", spot_state_name(st.spot[i].state), st.spot[i].score,
                      st.spot[i].gap);
    }
    if (n < (int)sizeof buf) snprintf(buf + n, sizeof buf - n, "]}\n");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
}

static httpd_handle_t start_webserver(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;       /* /snapshot runs a JPEG encoder on this stack */
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed");
        return NULL;
    }
    httpd_uri_t snap = { .uri = "/snapshot", .method = HTTP_GET, .handler = snapshot_handler };
    httpd_uri_t st   = { .uri = "/state",    .method = HTTP_GET, .handler = state_handler };
    httpd_register_uri_handler(server, &snap);
    httpd_uri_t aim = { .uri = "/aim", .method = HTTP_GET, .handler = snapshot_handler,
                        .user_ctx = (void *)1 };
    httpd_register_uri_handler(server, &aim);
    httpd_uri_t stats = { .uri = "/stats", .method = HTTP_GET, .handler = stats_handler };
    httpd_register_uri_handler(server, &st);
    httpd_register_uri_handler(server, &stats);
    ESP_LOGI(TAG, "HTTP server up: /snapshot  /aim  /state  /stats");
    return server;
}

void app_main(void)
{
    /* NVS is required by the WiFi driver */
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    if (!camera_init()) return;

    /* Detection starts before WiFi: it needs no network, so a dead router must
       not stop it. */
    if (!pipeline_start()) return;

#if USE_TOF
    if (tof_init()) xTaskCreate(tof_task, "tof", 4096, NULL, 3, NULL);
#endif

    wifi_init_sta();        /* blocks until the first connection */
    start_webserver();
    bot_start();            /* does nothing without a Telegram token */
    ESP_LOGI(TAG, "ready");
}
