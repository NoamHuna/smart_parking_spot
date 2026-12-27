#include "spot_detect.h"
#include <stdlib.h>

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

void spot_update(spot_t *spot, uint16_t score)
{
    spot->score = score;

    spot_state_t seen = score >= SPOT_OCCUPIED_MIN ? SPOT_OCCUPIED
                      : score <= SPOT_FREE_MAX     ? SPOT_FREE
                                                   : SPOT_UNKNOWN;
    if (seen == SPOT_UNKNOWN || seen == spot->state) {   /* dead band, or no change */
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
