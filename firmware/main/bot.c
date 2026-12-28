/*
 * bot_task: you write to the bot from anywhere, the board answers which spots
 * are free. It never writes first.
 *
 *    Telegram --HTTPS--> bot_task <--copy under the mutex-- detect_task
 */
#include "bot.h"
#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "pipeline.h"
#include "telegram.h"

#define ERROR_WAIT_MS  5000

static const char *TAG = "bot";

/* One line for each spot, left to right: "Spot 3: probably taken", or "free, but tight"
 * when a neighbour leaves too little room to park. */
static void compose_answer(char *out, size_t size)
{
    pipeline_status_t st;
    pipeline_get_status(&st);

    if (!pipeline_is_fresh(&st)) {
        snprintf(out, size, "I don't know right now");
        return;
    }
    if (st.mode == LIGHT_BLIND) {
        snprintf(out, size, "Too dark to tell");
        return;
    }

    size_t n = 0;
    for (int i = 0; i < NUM_SPOTS && n < size; i++) {
        const char *state = st.spot[i].state == SPOT_FREE     ? "free"
                          : st.spot[i].state == SPOT_OCCUPIED ? "taken"
                                                              : "not sure";
        bool likely = st.spot[i].state != SPOT_UNKNOWN && !spot_is_sure(&st.spot[i], st.mode);
        n += snprintf(out + n, size - n, "%sSpot %d: %s%s%s",
                      i ? "\n" : "", i + 1, likely ? "probably " : "", state,
                      spot_is_tight(&st.spot[i]) ? ", but tight" : "");
    }
}

/* Not on the watchdog: it may rightly sleep for 25 s inside one call. */
static void bot_task(void *arg)
{
    char text[160];
    for (;;) {
        switch (telegram_wait_message()) {
        case TG_MESSAGE:
            compose_answer(text, sizeof(text));
            if (!telegram_send(text)) {
                ESP_LOGW(TAG, "answer not sent");
            }
            break;
        case TG_ERROR:                      /* no pause here would be a busy loop */
            vTaskDelay(pdMS_TO_TICKS(ERROR_WAIT_MS));
            break;
        case TG_NOTHING:
            break;
        }
    }
}

void bot_start(void)
{
    if (!telegram_init()) return;
    /* Same core as detection, but lower priority (3 against 5 and 6): the heavy
     * TLS maths can never delay a sample. TLS also needs the big stack. */
    if (xTaskCreatePinnedToCore(bot_task, "bot", 8192, NULL, 3, NULL, 1) != pdPASS) {
        ESP_LOGE(TAG, "task create failed");
    }
}
