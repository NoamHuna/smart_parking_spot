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
 * At night every difference shrinks with the light, so a parked car starts to
 * look like smooth asphalt. The night score is therefore relative: the same
 * difference, divided by the brightness of the spot itself.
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
    uint16_t     gap;         /* free length along the kerb in pixels, 0 = not measured */
    uint8_t      tight;       /* how many samples in a row the gap was too short */
} spot_t;

/* Day scores are the higher of two numbers: the mean difference in tenths (150 means
 * 15.0), and the relative night score times 5/4. The first alone missed a dark car in
 * the morning (186), the second alone nearly misses white cars.
 * From three board photos: parked cars 368 to 505, empty spots 60 and 126, road with
 * tree shadows 204, up to 263 in a bad place. */
#define SPOT_OCCUPIED_MIN  250
#define SPOT_FREE_MAX      220
#define SPOT_STREAK        3      /* samples in a row before the state changes */

/* Night scores are in thousandths of the spot's own brightness. From one night
 * photo: parked cars 399 to 484, bare road 75 to 127. No empty spot was measured
 * at night yet. */
#define NIGHT_OCCUPIED_MIN  200
#define NIGHT_FREE_MAX      150

/* Which rule to use, from the mean brightness of the whole frame (0-255). It is
 * 125 in the day photos and 37 in the night one. At 85 the weakest parked car
 * does not read as free yet by the day rule. Below 15 (a guess) the numbers are mostly noise. */
#define NIGHT_BELOW   85
#define BLIND_BELOW   15

typedef enum { LIGHT_BLIND = 0, LIGHT_NIGHT, LIGHT_DAY } light_t;

uint8_t  frame_light(const uint8_t *gray, uint32_t len);
light_t  light_mode(uint8_t light);
uint16_t spot_score(const uint8_t *gray, uint16_t width, spot_roi_t roi, light_t mode);
void     spot_update(spot_t *spot, uint16_t score, light_t mode);

/* True if the latest score is at least SURE_MARGIN percent past the limit of the
 * published state. False close to the limit, and while a change is being decided. */
#define SURE_MARGIN  10
bool     spot_is_sure(const spot_t *spot, light_t mode);

/* The free length along the kerb around the middle of an empty spot, in pixels: how far
 * it is to the nearest car on each side. 0 if the picture ends first, because then the
 * length is not known. */
uint16_t spot_gap(const uint8_t *gray, uint16_t width, spot_roi_t roi, light_t mode);

/* A free spot can still be too short to park in, when a neighbour sticks into it. From
 * two window pictures: a gap of 95 was too short, and with better parked neighbours it
 * would be 114 to 132. A family car is about 111 pixels long. */
#define GAP_MIN  105
void     spot_update_gap(spot_t *spot, uint16_t gap);
bool     spot_is_tight(const spot_t *spot);

const char *spot_state_name(spot_state_t s);
const char *light_name(light_t m);
