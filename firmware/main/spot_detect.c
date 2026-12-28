#include "spot_detect.h"
#include <stdlib.h>

uint8_t frame_light(const uint8_t *gray, uint32_t len)
{
    /* A sample is enough. 13 does not divide the width, so it is not a column. */
    uint32_t sum = 0, count = 0;
    for (uint32_t i = 0; i < len; i += 13) { sum += gray[i]; count++; }
    return count ? (uint8_t)(sum / count) : 0;
}

light_t light_mode(uint8_t light)
{
    return light < BLIND_BELOW ? LIGHT_BLIND : light < NIGHT_BELOW ? LIGHT_NIGHT : LIGHT_DAY;
}

uint16_t spot_score(const uint8_t *gray, uint16_t width, spot_roi_t roi, light_t mode)
{
    /* 255 * 2 * 320 * 240 = 39M, and 391M after * 10: fits in 32 bits */
    uint32_t diff = 0, light = 0, count = 0;
    for (uint16_t y = roi.y0; y + 1 < roi.y1; y++) {
        const uint8_t *row = &gray[(uint32_t)y * width];
        for (uint16_t x = roi.x0; x + 1 < roi.x1; x++) {
            diff += abs(row[x + 1] - row[x]) + abs(row[x + width] - row[x]);
            light += row[x];
            count++;
        }
    }
    uint64_t relative = light ? (uint64_t)diff * 1000 / light : 0;

    if (mode == LIGHT_DAY) {
        /* A white car has big differences, a dark car big relative ones: take the
         * higher. 5/4 puts the relative limit, 200, on the day limit, 250. */
        uint32_t plain = count ? diff * 10 / count : 0;
        relative = relative * 5 / 4;
        if (plain > relative) relative = plain;
    }
    return relative > UINT16_MAX ? UINT16_MAX : (uint16_t)relative;
}

void spot_update(spot_t *spot, uint16_t score, light_t mode)
{
    spot->score = score;

    uint16_t occupied_min = mode == LIGHT_DAY ? SPOT_OCCUPIED_MIN : NIGHT_OCCUPIED_MIN;
    uint16_t free_max     = mode == LIGHT_DAY ? SPOT_FREE_MAX     : NIGHT_FREE_MAX;

    spot_state_t seen = mode == LIGHT_BLIND   ? SPOT_UNKNOWN
                      : score >= occupied_min ? SPOT_OCCUPIED
                      : score <= free_max     ? SPOT_FREE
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

bool spot_is_sure(const spot_t *spot, light_t mode)
{
    uint32_t occupied_min = mode == LIGHT_DAY ? SPOT_OCCUPIED_MIN : NIGHT_OCCUPIED_MIN;
    uint32_t free_max     = mode == LIGHT_DAY ? SPOT_FREE_MAX     : NIGHT_FREE_MAX;
    uint32_t score = spot->score;

    if (mode == LIGHT_BLIND) return false;
    if (spot->state == SPOT_OCCUPIED) return score * 100 >= occupied_min * (100 + SURE_MARGIN);
    if (spot->state == SPOT_FREE)     return score * 100 <= free_max * (100 - SURE_MARGIN);
    return false;
}

/* Is there a car in this 5 pixel wide slice of the kerb lane? */
static bool slice_is_busy(const uint8_t *gray, uint16_t width, spot_roi_t roi, int x, light_t mode)
{
    spot_roi_t slice = { (uint16_t)x, roi.y0, (uint16_t)(x + 6), roi.y1 };
    return spot_score(gray, width, slice, mode) >=
           (mode == LIGHT_DAY ? SPOT_OCCUPIED_MIN : NIGHT_OCCUPIED_MIN);
}

uint16_t spot_gap(const uint8_t *gray, uint16_t width, spot_roi_t roi, light_t mode)
{
    if (mode == LIGHT_BLIND) return 0;

    int left = (roi.x0 + roi.x1) / 2, right = left;
    while (!slice_is_busy(gray, width, roi, left, mode))  if (--left < 0) return 0;
    while (!slice_is_busy(gray, width, roi, right, mode)) if (++right + 6 > width) return 0;
    /* a slice turns busy when about half of it touches the car */
    return right > left ? (uint16_t)(right - left) : 0;
}

void spot_update_gap(spot_t *spot, uint16_t gap)
{
    spot->gap = gap;
    if (gap == 0 || gap >= GAP_MIN) spot->tight = 0;
    else if (spot->tight < SPOT_STREAK) spot->tight++;
}

bool spot_is_tight(const spot_t *spot)
{
    return spot->state == SPOT_FREE && spot->tight >= SPOT_STREAK;
}

const char *spot_state_name(spot_state_t s)
{
    return s == SPOT_FREE ? "FREE" : s == SPOT_OCCUPIED ? "OCCUPIED" : "UNKNOWN";
}

const char *light_name(light_t m)
{
    return m == LIGHT_DAY ? "day" : m == LIGHT_NIGHT ? "night" : "blind";
}
