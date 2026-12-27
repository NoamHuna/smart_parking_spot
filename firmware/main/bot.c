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

static void compose_answer(char *out, size_t size)
{
    pipeline_status_t st;
    pipeline_get_status(&st);

    switch (pipeline_overall(&st)) {
    case SPOT_FREE: {
        int n = snprintf(out, size, "Free spots:");
        for (int i = 0; i < NUM_SPOTS; i++) {
            if (st.spot[i].state == SPOT_FREE) {
                n += snprintf(out + n, size - n, " %d", i + 1);
            }
        }
        break;
    }
    case SPOT_OCCUPIED:
        snprintf(out, size, "All spots are taken");
        break;
    default:                                /* SPOT_UNKNOWN */
        snprintf(out, size, st.mode == LIGHT_BLIND ? "Too dark to tell" : "I don't know right now");
        break;
    }
}

/* Not on the watchdog: it may rightly sleep for 25 s inside one call. */
static void bot_task(void *arg)
{
    char text[128];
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
