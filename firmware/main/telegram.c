#include "telegram.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cJSON.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "wifi_secrets.h"

/* Older copies of wifi_secrets.h do not have these two. */
#ifndef TELEGRAM_BOT_TOKEN
#define TELEGRAM_BOT_TOKEN ""
#endif
#ifndef TELEGRAM_CHAT_ID
#define TELEGRAM_CHAT_ID ""
#endif

#define POLL_S         25                   /* Telegram holds the request this long */
#define HTTP_TIMEOUT   ((POLL_S + 10) * 1000)
#define BUF_SIZE       (32 * 1024)          /* one update; lives in PSRAM */

static const char *TAG = "telegram";

static esp_http_client_handle_t s_client;   /* kept open: a TLS handshake is slow */
static char   *s_buf;
static size_t  s_len;
static int64_t s_offset;                    /* next update id we have not seen */

static esp_err_t on_http(esp_http_client_event_t *e)
{
    if (e->event_id == HTTP_EVENT_ON_DATA) {
        size_t room = BUF_SIZE - 1 - s_len;
        size_t n = (size_t)e->data_len < room ? (size_t)e->data_len : room;
        memcpy(s_buf + s_len, e->data, n);
        s_len += n;
    }
    return ESP_OK;
}

/* POST json to a bot method. The answer ends up in s_buf, 0-terminated. */
static bool call(const char *method, const char *json)
{
    if (!s_buf) return false;               /* telegram_init() failed or was not called */

    char url[160];
    snprintf(url, sizeof url, "https://api.telegram.org/bot%s/%s", TELEGRAM_BOT_TOKEN, method);

    if (!s_client) {
        const esp_http_client_config_t cfg = {
            .url = url, .event_handler = on_http, .timeout_ms = HTTP_TIMEOUT,
            .crt_bundle_attach = esp_crt_bundle_attach,   /* checks who we talk to */
            .keep_alive_enable = true,
        };
        s_client = esp_http_client_init(&cfg);
        if (!s_client) return false;
    }
    s_len = 0;
    esp_http_client_set_url(s_client, url);
    esp_http_client_set_method(s_client, HTTP_METHOD_POST);
    esp_http_client_set_header(s_client, "Content-Type", "application/json");
    esp_http_client_set_post_field(s_client, json, strlen(json));

    esp_err_t err = esp_http_client_perform(s_client);
    int status = err == ESP_OK ? esp_http_client_get_status_code(s_client) : 0;
    s_buf[s_len] = 0;
    if (status == 200) return true;

    /* The url holds the token, so never print it. 401: bad token. 409: another
     * program, such as server/bot.py, is using the same bot. */
    ESP_LOGW(TAG, "%s failed: %s, status %d", method, esp_err_to_name(err), status);
    esp_http_client_cleanup(s_client);      /* start clean next time */
    s_client = NULL;
    return false;
}

bool telegram_init(void)
{
    if (!TELEGRAM_BOT_TOKEN[0] || !TELEGRAM_CHAT_ID[0]) {
        ESP_LOGW(TAG, "no TELEGRAM_* in wifi_secrets.h: bot is off");
        return false;
    }
    s_buf = heap_caps_malloc(BUF_SIZE, MALLOC_CAP_SPIRAM);
    return s_buf != NULL;
}

tg_result_t telegram_wait_message(void)
{
    char req[128];
    snprintf(req, sizeof req,
             "{\"offset\":%" PRId64 ",\"limit\":1,\"timeout\":%d,\"allowed_updates\":[\"message\"]}",
             s_offset, POLL_S);
    if (!call("getUpdates", req) || !s_buf) return TG_ERROR;

    /* Step past this update first, even if we cannot read the rest of it.
     * Otherwise one odd message would come back forever. */
    const char *id = strstr(s_buf, "\"update_id\":");
    if (!id) return TG_NOTHING;
    s_offset = strtoll(id + strlen("\"update_id\":"), NULL, 10) + 1;

    /* Anyone can write to a bot. Answer only its owner. */
    cJSON *root = cJSON_Parse(s_buf);
    cJSON *update = cJSON_GetArrayItem(cJSON_GetObjectItem(root, "result"), 0);
    cJSON *chat = cJSON_GetObjectItem(cJSON_GetObjectItem(update, "message"), "chat");
    cJSON *chat_id = cJSON_GetObjectItem(chat, "id");
    bool owner = cJSON_IsNumber(chat_id) &&
                 (int64_t)chat_id->valuedouble == strtoll(TELEGRAM_CHAT_ID, NULL, 10);
    cJSON_Delete(root);
    if (!owner) ESP_LOGW(TAG, "ignored a message that is not from the owner");
    return owner ? TG_MESSAGE : TG_NOTHING;
}

bool telegram_send(const char *text)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "chat_id", TELEGRAM_CHAT_ID);
    cJSON_AddStringToObject(root, "text", text);
    char *json = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if (!json) return false;

    /* A second try: the kept-open connection may have died while idle. */
    bool ok = call("sendMessage", json) || call("sendMessage", json);
    cJSON_free(json);
    return ok;
}
