#include "pipeline.h"
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_camera.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"

/* 1: wake on a fixed schedule. 0: sleep CAPTURE_MS after the work, which drifts.
 * The real work is shorter than one 10 ms tick, so the drift only shows when
 * EXTRA_WORK_MS adds some. Compare period_us in /stats. See firmware/EXPERIMENTS.md */
#define FIXED_RATE     1
#define EXTRA_WORK_MS  0

static const char *TAG = "pipeline";

/* Where the spots are in the 320x240 frame, read off an /aim picture taken from the
 * window in the evening of 2026-12-27. They start below the driving lane and stop above
 * the white kerb line. If the board moves, take a new picture and update these. */
static const spot_roi_t ROI[NUM_SPOTS] = {
    { .x0 =   0, .y0 = 136, .x1 =  38, .y1 = 180 },   /* 1: left edge, only the end of the car shows */
    { .x0 =  48, .y0 = 130, .x1 = 150, .y1 = 180 },   /* 2 */
    { .x0 = 172, .y0 = 126, .x1 = 262, .y1 = 178 },   /* 3 */
    { .x0 = 300, .y0 = 138, .x1 = 320, .y1 = 170 },   /* 4: weak, only a corner of the car shows */
};

/* Too little of the car is in view here to be sure, whatever the score says. */
static const bool HARD_TO_SEE[NUM_SPOTS] = { [3] = true };

static QueueHandle_t     s_frames;    /* holds camera_fb_t * */
static SemaphoreHandle_t s_lock;      /* protects s_status */
static pipeline_status_t s_status;

/* ---------------- capture: one frame every CAPTURE_MS ---------------- */
static void capture_task(void *arg)
{
    int64_t last_us = 0;
#if FIXED_RATE
    TickType_t wake = xTaskGetTickCount();
#endif
    esp_task_wdt_add(NULL);

    for (;;) {
        esp_task_wdt_reset();

        /* how regular is this loop? (visible in /stats) */
        int64_t now_us = esp_timer_get_time();
        xSemaphoreTake(s_lock, portMAX_DELAY);
        if (last_us) timing_add(&s_status.period, now_us - last_us);
        s_status.capture_stack_free = uxTaskGetStackHighWaterMark(NULL);
        xSemaphoreGive(s_lock);
        last_us = now_us;

        /* Pass the pointer, not the pixels. On success detect_task owns the frame. */
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            ESP_LOGW(TAG, "no frame");
        } else if (xQueueSend(s_frames, &fb, 0) != pdTRUE) {
            esp_camera_fb_return(fb);      /* still ours: nobody else will */
            xSemaphoreTake(s_lock, portMAX_DELAY);
            s_status.dropped++;
            xSemaphoreGive(s_lock);
        }

#if EXTRA_WORK_MS
        esp_rom_delay_us(EXTRA_WORK_MS * 1000);             /* busy, like real work */
#endif

#if FIXED_RATE
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(CAPTURE_MS));  /* counts from the last wake-up */
#else
        vTaskDelay(pdMS_TO_TICKS(CAPTURE_MS));              /* counts from now */
#endif
    }
}

/* ---------------- detect: frame in, decision out ---------------- */
static void detect_task(void *arg)
{
    spot_t spot[NUM_SPOTS] = {0};     /* private to this task: no lock needed */
    esp_task_wdt_add(NULL);

    for (;;) {
        esp_task_wdt_reset();

        /* A timeout, not portMAX_DELAY: with no frames we still have to feed
         * the watchdog. */
        camera_fb_t *fb = NULL;
        if (xQueueReceive(s_frames, &fb, pdMS_TO_TICKS(2 * CAPTURE_MS)) != pdTRUE) {
            continue;
        }
        int64_t start_us = esp_timer_get_time();

        uint8_t light = frame_light(fb->buf, fb->len);
        light_t mode = light_mode(light);
        for (int i = 0; i < NUM_SPOTS; i++) {
            spot_update(&spot[i], spot_score(fb->buf, fb->width, ROI[i], mode), mode);
        }
        esp_camera_fb_return(fb);     /* pixels no longer needed */

        int64_t work_us = esp_timer_get_time() - start_us;
        /* publish: only a short copy happens under the lock */
        xSemaphoreTake(s_lock, portMAX_DELAY);
        memcpy(s_status.spot, spot, sizeof spot);
        s_status.light = light;
        s_status.mode = mode;
        s_status.updated_us = esp_timer_get_time();
        timing_add(&s_status.work, work_us);
        s_status.detect_stack_free = uxTaskGetStackHighWaterMark(NULL);
        xSemaphoreGive(s_lock);
    }
}

/* ---------------- public API ---------------- */
bool pipeline_start(void)
{
    s_lock   = xSemaphoreCreateMutex();
    s_frames = xQueueCreate(1, sizeof(camera_fb_t *));
    if (!s_lock || !s_frames) { ESP_LOGE(TAG, "out of memory"); return false; }

    /* Core 1: WiFi and the camera driver's own task run on core 0. Capture has
     * the higher priority, so a long detection cannot delay the sampling. */
    if (xTaskCreatePinnedToCore(detect_task,  "detect",  4096, NULL, 5, NULL, 1) != pdPASS ||
        xTaskCreatePinnedToCore(capture_task, "capture", 4096, NULL, 6, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
        return false;
    }
    return true;
}

void pipeline_get_status(pipeline_status_t *out)
{
    xSemaphoreTake(s_lock, portMAX_DELAY);
    *out = s_status;
    xSemaphoreGive(s_lock);
}

void pipeline_draw_spots(uint8_t *gray, uint16_t width)
{
    for (int i = 0; i < NUM_SPOTS; i++) {
        const spot_roi_t r = ROI[i];
        for (uint16_t x = r.x0; x < r.x1; x++) {
            gray[r.y0 * width + x] = gray[(r.y1 - 1) * width + x] = 255;
        }
        for (uint16_t y = r.y0; y < r.y1; y++) {
            gray[y * width + r.x0] = gray[y * width + r.x1 - 1] = 255;
        }
    }
}

bool pipeline_is_fresh(const pipeline_status_t *s)
{
    int64_t age_us = esp_timer_get_time() - s->updated_us;
    return s->updated_us != 0 && age_us <= RESULT_STALE_MS * 1000LL;
}

bool pipeline_is_sure(const pipeline_status_t *s, int i)
{
    return !HARD_TO_SEE[i] && spot_is_sure(&s->spot[i], s->mode);
}

spot_state_t pipeline_overall(const pipeline_status_t *s)
{
    if (!pipeline_is_fresh(s)) return SPOT_UNKNOWN;

    bool all_occupied = true;
    for (int i = 0; i < NUM_SPOTS; i++) {
        if (s->spot[i].state == SPOT_FREE) return SPOT_FREE;
        if (s->spot[i].state != SPOT_OCCUPIED) all_occupied = false;
    }
    return all_occupied ? SPOT_OCCUPIED : SPOT_UNKNOWN;
}
