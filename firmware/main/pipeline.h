#pragma once
/*
 * capture_task --(queue of camera_fb_t*)--> detect_task --(mutex)--> HTTP
 *
 * A frame has exactly one owner at a time. Whoever holds the pointer last must
 * give it back with esp_camera_fb_return(), or the camera runs out of buffers.
 */
#include <stdbool.h>
#include <stdint.h>
#include "spot_detect.h"
#include "timing.h"

#define FRAME_W          320
#define FRAME_H          240
#define NUM_SPOTS        4
#define CAPTURE_MS       1000
#define RESULT_STALE_MS  5000    /* older than this: do not trust the result */

/* Everything the HTTP side may read. Always copied as a whole. */
typedef struct {
    spot_t   spot[NUM_SPOTS];
    uint8_t  light;              /* mean brightness of the last frame, 0-255 */
    light_t  mode;               /* which rule was used: day, night or too dark */
    int64_t  updated_us;         /* esp_timer time of the last result, 0 = never */
    timing_t period;             /* time between two capture_task wake-ups */
    timing_t work;               /* time detect_task spends on one frame */
    uint32_t dropped;            /* frames given back because the queue was full */
    uint32_t capture_stack_free; /* smallest free stack ever seen, in bytes */
    uint32_t detect_stack_free;
} pipeline_status_t;

bool pipeline_start(void);
void pipeline_get_status(pipeline_status_t *out);

/* Draws the spot rectangles into a frame that the caller owns. */
void pipeline_draw_spots(uint8_t *gray, uint16_t width);

/* False if there is no result yet, or it is older than RESULT_STALE_MS. */
bool pipeline_is_fresh(const pipeline_status_t *s);

/* Is the answer for spot i (from 0) clear, or only likely? A spot that the camera
 * hardly sees is never clear. */
bool pipeline_is_sure(const pipeline_status_t *s, int i);

/* FREE if any spot is free, OCCUPIED if all are, otherwise UNKNOWN. */
spot_state_t pipeline_overall(const pipeline_status_t *s);
