#pragma once
/*
 * The smallest possible Telegram client: wait for a message, send a message.
 *
 * The board always calls out to Telegram over HTTPS, and never accepts a
 * connection from the internet. That is why it works from anywhere without
 * opening a port in the home router.
 *
 * Not thread-safe: only one task may use it.
 */
#include <stdbool.h>

typedef enum {
    TG_ERROR = 0,   /* no network, bad token... wait a little before retrying */
    TG_NOTHING,     /* the wait ended with no message for us; just call again */
    TG_MESSAGE,     /* the owner wrote something */
} tg_result_t;

/* False if the token or chat id is missing from wifi_secrets.h. */
bool telegram_init(void);

/* Blocks until a message arrives, for up to about 25 seconds. */
tg_result_t telegram_wait_message(void);

/* Sends UTF-8 text to the owner. Blocks for up to about 35 seconds. */
bool telegram_send(const char *text);
