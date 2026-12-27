/*
 * Parking node — ESP32-CAM: camera + ToF distance sensor + WiFi + HTTP server.
 *
 * Endpoints the Raspberry Pi / server calls over home WiFi:
 *    GET /snapshot  -> a fresh JPEG from the camera
 *    GET /state     -> "FREE" / "OCCUPIED" / "UNKNOWN"   (live, from the ToF)
 *
 * WiFi credentials live in wifi_secrets.h (git-ignored). On a fresh clone:
 * copy wifi_secrets.h.example -> wifi_secrets.h and fill in your network.
 *
 * I2C note (untested on the combined board yet): the camera's SCCB bus is on
 * GPIO26/27 (internal to the module); the ToF's I2C is on GPIO13/14 (the free
 * lower-header pins — the camera owns 21/22/23). They don't share pins. If the
 * two ever collide over an I2C *controller* on real hardware, move the ToF to
 * I2C_NUM_1 in tof_init().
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
#include "vl53l1x.h"
#include "wifi_secrets.h"    /* defines WIFI_SSID / WIFI_PASS (git-ignored) */

/* ---------------- CONFIG ---------------- */
/* Reconnect delay doubles from MIN up to MAX, and never gives up: the node is
 * unattended, so it has to survive a router reboot on its own. */
#define WIFI_RETRY_MIN_MS  500
#define WIFI_RETRY_MAX_MS  30000

/* ToF (VL53L1X) on the ESP32-CAM lower header. 100kHz = breadboard-safe. */
#define TOF_SDA_GPIO   13
#define TOF_SCL_GPIO   14
#define TOF_BUS_HZ     100000

/* Occupancy decision — hysteresis (two thresholds so sensor noise near the
 * boundary can't make the state chatter). Occupied when closer than ENTER,
 * free when farther than EXIT, hold the current state in the dead band. */
#define OCC_ENTER_MM   900
#define OCC_EXIT_MM    1100
#define SAMPLE_MS      100          /* 10 Hz sensor loop */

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

/* Shared occupancy state: written by sensor_task, read by the HTTP handler.
 * -1 = unknown (sensor not up), 0 = free, 1 = occupied. It's a single word, so
 * a plain volatile is safe on the ESP32 (an aligned 32-bit read/write is
 * atomic) — no mutex needed to protect one value. */
static volatile int g_occupied = -1;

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
        .pixel_format = PIXFORMAT_JPEG, .frame_size = FRAMESIZE_VGA,
        .jpeg_quality = 12, .fb_count = 1,
        .fb_location = CAMERA_FB_IN_PSRAM, .grab_mode = CAMERA_GRAB_WHEN_EMPTY,
    };
    esp_err_t err = esp_camera_init(&config);
    if (err != ESP_OK) { ESP_LOGE(TAG, "camera init failed: 0x%x", err); return false; }
    return true;
}

/* ---------------- ToF distance sensor (VL53L1X) ---------------- */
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

/* The detector loop: read distance, decide occupied/free with hysteresis,
 * publish the result into g_occupied for the HTTP handler to serve. */
static void sensor_task(void *arg)
{
    bool occ = false;
    for (;;) {
        uint16_t mm = vl53l1x_get_mm(&g_dev);   /* read+clear; sole bus user -> no lock */

        /* mm == 0 means "no valid target" -> nothing parked -> FREE. */
        if (!occ && mm > 0 && mm < OCC_ENTER_MM) {
            occ = true;                          /* crossed the near threshold */
        } else if (occ && (mm == 0 || mm > OCC_EXIT_MM)) {
            occ = false;                         /* crossed the far threshold  */
        }
        /* else: inside the dead band -> hold current state (the hysteresis) */

        g_occupied = occ ? 1 : 0;
        vTaskDelay(pdMS_TO_TICKS(SAMPLE_MS));
    }
}

/* ---------------- HTTP handlers ---------------- */
static esp_err_t snapshot_handler(httpd_req_t *req)
{
    /* The driver has one buffer and refills it right after the last request, so
       the waiting frame can be hours old. Drop it and take a new one. */
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb) {
        esp_camera_fb_return(fb);
        fb = esp_camera_fb_get();
    }
    if (!fb) {
        httpd_resp_send_500(req);
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Content-Disposition", "inline; filename=spot.jpg");
    esp_err_t res = httpd_resp_send(req, (const char *)fb->buf, fb->len);
    esp_camera_fb_return(fb);
    return res;
}

static esp_err_t state_handler(httpd_req_t *req)
{
    const char *state = (g_occupied == 1) ? "OCCUPIED"
                      : (g_occupied == 0) ? "FREE"
                                          : "UNKNOWN";   /* sensor not up yet */
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, state, HTTPD_RESP_USE_STRLEN);
}

static httpd_handle_t start_webserver(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    if (httpd_start(&server, &config) != ESP_OK) {
        ESP_LOGE(TAG, "httpd start failed");
        return NULL;
    }
    httpd_uri_t snap = { .uri = "/snapshot", .method = HTTP_GET, .handler = snapshot_handler };
    httpd_uri_t st   = { .uri = "/state",    .method = HTTP_GET, .handler = state_handler };
    httpd_register_uri_handler(server, &snap);
    httpd_register_uri_handler(server, &st);
    ESP_LOGI(TAG, "HTTP server up: /snapshot  /state");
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

    /* If the ToF fails to come up we keep going — the camera + HTTP are still
       useful, and /state simply reports UNKNOWN until the sensor is fixed. */
    bool tof_ok = tof_init();
    if (!tof_ok) ESP_LOGW(TAG, "no ToF; /state will report UNKNOWN");

    wifi_init_sta();
    start_webserver();

    if (tof_ok) {
        xTaskCreatePinnedToCore(sensor_task, "sensor", 4096, NULL, 6, NULL, 1);
    }
    ESP_LOGI(TAG, "ready");
}
