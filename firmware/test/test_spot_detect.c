/*
 * Runs on a laptop, no board needed. From firmware/:
 *   cc -Wall -Wextra -Imain test/test_spot_detect.c main/spot_detect.c -o /tmp/spot_test && /tmp/spot_test
 */
#include <stdio.h>
#include <string.h>
#include "spot_detect.h"

#define W 320
#define H 240
static uint8_t img[W * H];
static int failed;

static void check(const char *what, long got, long want)
{
    int ok = got == want;
    printf("%s  %s (got %ld, want %ld)\n", ok ? "ok  " : "FAIL", what, got, want);
    if (!ok) failed = 1;
}

static void feed(spot_t *s, uint16_t score, int times)
{
    while (times--) spot_update(s, score, LIGHT_DAY);
}

int main(void)
{
    const spot_roi_t roi = { 10, 10, 60, 40 }, all = { 0, 0, W, H };

    memset(img, 90, sizeof img);
    check("flat asphalt scores 0", spot_score(img, W, roi, LIGHT_DAY), 0);

    for (int i = 0; i < W * H; i++) img[i] = (130 + (i % W) * 2) % 256;
    check("gentle ramp on light asphalt: 2.0 per pixel", spot_score(img, W, roi, LIGHT_DAY), 20);

    for (int i = 0; i < W * H; i++) img[i] = ((i % W + i / W) & 1) ? 255 : 0;
    check("checkerboard, full frame: no overflow", spot_score(img, W, all, LIGHT_DAY), 5100);

    memset(img, 90, sizeof img);
    for (int y = 0; y < H; y++) { img[y * W + 60] = 255; img[y * W + 9] = 255; }
    for (int x = 0; x < W; x++) { img[40 * W + x] = 255; img[9 * W + x] = 255; }
    check("pixels outside the ROI are ignored", spot_score(img, W, roi, LIGHT_DAY), 0);

    spot_t s = {0};
    feed(&s, 300, SPOT_STREAK - 1);
    check("not decided before the streak", s.state, SPOT_UNKNOWN);
    feed(&s, 300, 1);
    check("occupied after the streak", s.state, SPOT_OCCUPIED);
    feed(&s, (SPOT_FREE_MAX + SPOT_OCCUPIED_MIN) / 2, 10);
    check("dead band holds the state", s.state, SPOT_OCCUPIED);
    feed(&s, 20, SPOT_STREAK - 1);
    feed(&s, 300, 1);
    feed(&s, 20, SPOT_STREAK - 1);
    check("an interrupted streak starts over", s.state, SPOT_OCCUPIED);
    feed(&s, 20, 1);
    check("free after a full streak", s.state, SPOT_FREE);
    feed(&s, 300, 1);
    check("a passing car does not flip it", s.state, SPOT_FREE);

    for (int i = 0; i < SPOT_STREAK - 1; i++) spot_update(&s, 20, LIGHT_BLIND);
    check("a short dark moment changes nothing", s.state, SPOT_FREE);
    spot_update(&s, 20, LIGHT_BLIND);
    check("too dark: unknown, not free", s.state, SPOT_UNKNOWN);
    for (int i = 0; i < 10; i++) spot_update(&s, 300, LIGHT_BLIND);
    check("too dark: noise is not a car", s.state, SPOT_UNKNOWN);

    for (int i = 0; i < SPOT_STREAK; i++) spot_update(&s, 215, LIGHT_NIGHT);
    check("215 at night is a car", s.state, SPOT_OCCUPIED);
    feed(&s, 215, SPOT_STREAK);
    check("215 by day is not", s.state, SPOT_FREE);

    s = (spot_t){ .state = SPOT_OCCUPIED, .score = 257 };
    check("night 257 is surely taken", spot_is_sure(&s, LIGHT_NIGHT), 1);
    check("day 257 is only probably taken", spot_is_sure(&s, LIGHT_DAY), 0);
    s.score = 53;
    check("taken, but now looks empty: not sure", spot_is_sure(&s, LIGHT_NIGHT), 0);
    s.state = SPOT_FREE;
    check("night 53 is surely free", spot_is_sure(&s, LIGHT_NIGHT), 1);
    s.score = 211;
    check("day 211 (tree shadows) is only probably free", spot_is_sure(&s, LIGHT_DAY), 0);
    check("too dark is never sure", spot_is_sure(&s, LIGHT_BLIND), 0);

    /* day: 40 grey levels between 4-pixel stripes, once dark and once light */
    for (int i = 0; i < W * H; i++) img[i] = ((i % W / 4) & 1) ? 45 : 5;
    check("day: a dark car counts by its relative score", spot_score(img, W, roi, LIGHT_DAY) >= SPOT_OCCUPIED_MIN, 1);
    for (int i = 0; i < W * H; i++) img[i] = ((i % W / 4) & 1) ? 180 : 140;
    check("day: the same stripes on light asphalt do not", spot_score(img, W, roi, LIGHT_DAY) <= SPOT_FREE_MAX, 1);

    /* the same picture at a quarter of the light */
    for (int i = 0; i < W * H; i++) img[i] = ((i % W / 4) & 1) ? 200 : 80;
    long bright = spot_score(img, W, roi, LIGHT_NIGHT);
    for (int i = 0; i < W * H; i++) img[i] /= 4;
    check("the night score ignores the light level", spot_score(img, W, roi, LIGHT_NIGHT), bright);
    memset(img, 0, sizeof img);
    check("a black picture does not divide by zero", spot_score(img, W, roi, LIGHT_NIGHT), 0);
    check("light 14 is blind", light_mode(14), LIGHT_BLIND);
    check("light 37 is night", light_mode(37), LIGHT_NIGHT);
    check("light 125 is day", light_mode(125), LIGHT_DAY);

    /* road with a striped car on each side: 100 free pixels between them */
    const spot_roi_t mid = { 130, 100, 190, 140 };
    memset(img, 150, sizeof img);
    check("no car in view on either side: gap not known", spot_gap(img, W, mid, LIGHT_DAY), 0);
    for (int i = 0; i < W * H; i++) {
        int x = i % W;
        if (x < 110 || x >= 210) img[i] = (x / 3 & 1) ? 220 : 40;
    }
    long gap = spot_gap(img, W, mid, LIGHT_DAY);
    check("gap between two cars, within 6 pixels", gap >= 94 && gap <= 106, 1);
    check("the car itself has no gap", spot_gap(img, W, (spot_roi_t){ 10, 100, 70, 140 }, LIGHT_DAY), 0);

    s = (spot_t){ .state = SPOT_FREE };
    for (int i = 0; i < SPOT_STREAK - 1; i++) spot_update_gap(&s, GAP_MIN - 1);
    check("not tight before the streak", spot_is_tight(&s), 0);
    spot_update_gap(&s, GAP_MIN - 1);
    check("tight after the streak", spot_is_tight(&s), 1);
    spot_update_gap(&s, GAP_MIN);
    check("a long gap clears it", spot_is_tight(&s), 0);

    memset(img, 90, sizeof img);
    check("brightness of a flat frame", frame_light(img, sizeof img), 90);

    puts(failed ? "\nSOME CHECKS FAILED" : "\nall good");
    return failed;
}
