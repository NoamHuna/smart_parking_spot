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
    while (times--) spot_update(s, score, false);
}

int main(void)
{
    const spot_roi_t roi = { 10, 10, 60, 40 }, all = { 0, 0, W, H };

    memset(img, 90, sizeof img);
    check("flat asphalt scores 0", spot_score(img, W, roi), 0);

    for (int i = 0; i < W * H; i++) img[i] = (i % W) * 2 % 256;
    check("gentle ramp: 2.0 per pixel", spot_score(img, W, roi), 20);

    for (int i = 0; i < W * H; i++) img[i] = ((i % W + i / W) & 1) ? 255 : 0;
    check("checkerboard, full frame: no overflow", spot_score(img, W, all), 5100);

    memset(img, 90, sizeof img);
    for (int y = 0; y < H; y++) { img[y * W + 60] = 255; img[y * W + 9] = 255; }
    for (int x = 0; x < W; x++) { img[40 * W + x] = 255; img[9 * W + x] = 255; }
    check("pixels outside the ROI are ignored", spot_score(img, W, roi), 0);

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

    for (int i = 0; i < SPOT_STREAK - 1; i++) spot_update(&s, 20, true);
    check("a short dark moment changes nothing", s.state, SPOT_FREE);
    spot_update(&s, 20, true);
    check("dark: unknown, not free", s.state, SPOT_UNKNOWN);
    for (int i = 0; i < 10; i++) spot_update(&s, 300, true);
    check("dark: noise is not a car", s.state, SPOT_UNKNOWN);
    feed(&s, 300, SPOT_STREAK);
    check("decides again when the light is back", s.state, SPOT_OCCUPIED);

    memset(img, 90, sizeof img);
    check("brightness of a flat frame", frame_light(img, sizeof img), 90);

    puts(failed ? "\nSOME CHECKS FAILED" : "\nall good");
    return failed;
}
