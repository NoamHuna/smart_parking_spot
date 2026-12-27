#include "pipeline.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_camera.h"
#include "esp_log.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"

static const char *TAG = "pipeline";

/* Where the spots are in the 320x240 frame. Placeholders from a phone photo:
 * replace them with coordinates from a /snapshot taken by the board. */
static const spot_roi_t ROI[NUM_SPOTS] = {
    { .x0 =  55, .y0 = 73, .x1 = 137, .y1 = 110 },
    { .x0 = 151, .y0 = 73, .x1 = 242, .y1 = 110 },
};

static QueueHandle_t     s_frames;    /* holds camera_fb_t * */
static SemaphoreHandle_t s_lock;      /* protects s_status */
static pipeline_status_t s_status;

/* ---------------- capture: one frame every CAPTURE_MS ---------------- */
static void capture_task(void *arg)
{
    int64_t last_us = 0;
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

        /* TODO 3: hand one frame to detect_task.
         *
         *  - esp_camera_fb_get() returns NULL on failure
         *  - put the POINTER in s_frames, without waiting
         *  - if the queue is full, who owns the frame now? Give it back, and
         *    count it in s_status.dropped (under the lock) */

        /* TODO 5: this drifts, because the work above is added to every
         * period. Record /stats first, then switch to vTaskDelayUntil() and
         * compare. */
        vTaskDelay(pdMS_TO_TICKS(CAPTURE_MS));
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

        /* TODO 4: score every spot, then publish.
         *
         *  - for each ROI: spot_score(fb->buf, fb->width, ROI[i]), spot_update()
         *  - give the frame back as soon as the pixels are no longer needed
         *  - copy spot[] and updated_us into s_status under s_lock. Keep the
         *    slow work outside the lock: who would wait for it? */
        (void)spot; (void)ROI;      /* remove this line once they are used */
        esp_camera_fb_return(fb);

        int64_t work_us = esp_timer_get_time() - start_us;
        xSemaphoreTake(s_lock, portMAX_DELAY);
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

spot_state_t pipeline_overall(const pipeline_status_t *s)
{
    int64_t age_us = esp_timer_get_time() - s->updated_us;
    if (s->updated_us == 0 || age_us > RESULT_STALE_MS * 1000LL) return SPOT_UNKNOWN;

    bool all_occupied = true;
    for (int i = 0; i < NUM_SPOTS; i++) {
        if (s->spot[i].state == SPOT_FREE) return SPOT_FREE;
        if (s->spot[i].state != SPOT_OCCUPIED) all_occupied = false;
    }
    return all_occupied ? SPOT_OCCUPIED : SPOT_UNKNOWN;
}
