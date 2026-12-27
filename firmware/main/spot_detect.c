#include "spot_detect.h"

uint16_t spot_score(const uint8_t *gray, uint16_t width, spot_roi_t roi)
{
    /* TODO 1: mean edge strength inside the ROI, in tenths.
     *
     * For each pixel, add |right - pixel| + |below - pixel|, then return
     * sum * 10 / count.
     *  - pixel (x, y) is gray[y * width + x]
     *  - stop one column and one row early, so "right" and "below" stay inside
     *  - which integer type can hold the sum for the largest possible ROI?
     *  - walk row by row, not column by column. Why does that matter in PSRAM? */
    (void)gray; (void)width; (void)roi;
    return 0;
}

void spot_update(spot_t *spot, uint16_t score)
{
    spot->score = score;

    /* TODO 2: hysteresis + debounce.
     *
     *  - score >= SPOT_OCCUPIED_MIN suggests OCCUPIED
     *  - score <= SPOT_FREE_MAX suggests FREE
     *  - in between: keep the current state and reset the streak
     *  - change spot->state only after SPOT_STREAK suggestions in a row, so a
     *    car that just drives past does not flip it */
}

const char *spot_state_name(spot_state_t s)
{
    return s == SPOT_FREE ? "FREE" : s == SPOT_OCCUPIED ? "OCCUPIED" : "UNKNOWN";
}
