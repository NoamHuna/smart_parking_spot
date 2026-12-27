#pragma once
/*
 * Decides whether one parking spot is free, from one grayscale frame.
 *
 * Plain C with no ESP-IDF calls, so it also builds and runs on a laptop:
 *    see firmware/test/test_spot_detect.c
 *
 * Idea: empty asphalt is smooth, a car is full of edges. The score is the mean
 * brightness difference between neighbouring pixels. Known weakness: hard
 * shadows on empty asphalt also make edges.
 *
 * Darkness breaks the idea: every difference shrinks with the light, so a parked
 * car starts to look like smooth asphalt. Below DARK_BELOW the answer is UNKNOWN.
 */
#include <stdbool.h>
#include <stdint.h>

typedef enum { SPOT_UNKNOWN = 0, SPOT_FREE, SPOT_OCCUPIED } spot_state_t;

/* Rectangle in frame pixels; x1/y1 are exclusive. */
typedef struct { uint16_t x0, y0, x1, y1; } spot_roi_t;

typedef struct {
    spot_state_t state;       /* the published, stable decision */
    spot_state_t candidate;   /* what the latest samples suggest */
    uint8_t      streak;      /* how many samples in a row suggested it */
    uint16_t     score;       /* latest score, for tuning */
} spot_t;

/* Scores are in tenths: 150 means a mean difference of 15.0.
 * From two board photos: parked cars scored 321 to 422, an empty spot 56, bare
 * road 55 to 211 (tree shadows are the high end). A spot-4-sized piece of a dark
 * car can be as low as 263, hence 250. */
#define SPOT_OCCUPIED_MIN  250
#define SPOT_FREE_MAX      220
#define SPOT_STREAK        3      /* samples in a row before the state changes */

/* Mean brightness of the whole frame, 0-255. The daytime photos are at 125. The
 * weakest parked car (332) would fall to SPOT_FREE_MAX at about 125 * 220/332 = 83.
 * Calculated, not measured: check it against night pictures. */
#define DARK_BELOW         85

uint8_t  frame_light(const uint8_t *gray, uint32_t len);
uint16_t spot_score(const uint8_t *gray, uint16_t width, spot_roi_t roi);
void     spot_update(spot_t *spot, uint16_t score, bool dark);
const char *spot_state_name(spot_state_t s);
