#include "spot_detect.h"
#include <stdlib.h>

uint8_t frame_light(const uint8_t *gray, uint32_t len)
{
    /* A sample is enough. 13 does not divide the width, so it is not a column. */
    uint32_t sum = 0, count = 0;
    for (uint32_t i = 0; i < len; i += 13) { sum += gray[i]; count++; }
    return count ? (uint8_t)(sum / count) : 0;
}

uint16_t spot_score(const uint8_t *gray, uint16_t width, spot_roi_t roi)
{
    /* 255 * 2 * 320 * 240 = 39M, and 391M after * 10: fits in 32 bits */
    uint32_t sum = 0, count = 0;
    for (uint16_t y = roi.y0; y + 1 < roi.y1; y++) {
        const uint8_t *row = &gray[(uint32_t)y * width];
        for (uint16_t x = roi.x0; x + 1 < roi.x1; x++) {
            sum += abs(row[x + 1] - row[x]) + abs(row[x + width] - row[x]);
            count++;
        }
    }
    return count ? (uint16_t)(sum * 10 / count) : 0;
}

void spot_update(spot_t *spot, uint16_t score, bool dark)
{
    spot->score = score;

    spot_state_t seen = dark                       ? SPOT_UNKNOWN
                      : score >= SPOT_OCCUPIED_MIN ? SPOT_OCCUPIED
                      : score <= SPOT_FREE_MAX     ? SPOT_FREE
                                                   : spot->state;   /* dead band: keep */
    if (seen == spot->state) {
        spot->streak = 0;
        return;
    }
    if (seen != spot->candidate) {
        spot->candidate = seen;
        spot->streak = 0;
    }
    if (++spot->streak >= SPOT_STREAK) {
        spot->state = seen;
        spot->streak = 0;
    }
}

const char *spot_state_name(spot_state_t s)
{
    return s == SPOT_FREE ? "FREE" : s == SPOT_OCCUPIED ? "OCCUPIED" : "UNKNOWN";
}
