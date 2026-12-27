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

/* TODO 6: write the answer into out.
 *
 *  1. Get a copy of the status: pipeline_get_status(). It takes the mutex for a
 *     moment and copies, so detect_task never waits for the network.
 *  2. pipeline_overall() gives one state for all the spots. Three cases:
 *       SPOT_UNKNOWN   say that you do not know. An old result counts as unknown.
 *       SPOT_OCCUPIED  say that everything is taken.
 *       SPOT_FREE      list the numbers of the free spots, left to right from 1.
 *  3. For the list, call snprintf() in a loop. n counts what is already written:
 *       n += snprintf(out + n, size - n, " %d", i + 1);
 */
static void compose_answer(char *out, size_t size)
{
    snprintf(out, size, "not written yet");
}

/* TODO 7: the task. Forever:
 *
 *  1. Call telegram_wait_message(). The task sleeps inside it and uses no CPU.
 *  2. TG_ERROR:   vTaskDelay() for ERROR_WAIT_MS, then try again. Why is it a
 *                 mistake to try again at once?
 *     TG_NOTHING: just go around again.
 *     TG_MESSAGE: compose_answer(), then telegram_send(). Log it if that fails.
 *
 * Think about it: why is this task not registered with the watchdog, although
 * capture_task and detect_task are?
 */
static void bot_task(void *arg)
{
    (void)compose_answer;
    ESP_LOGW(TAG, "bot_task is not written yet");
    vTaskDelete(NULL);      /* a FreeRTOS task must never return */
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
