#pragma once
/* Running min / mean / max of a duration in microseconds. Not thread safe: one
 * writer, and readers take a copy under the pipeline lock. */
#include <stdint.h>

typedef struct { int64_t min_us, max_us, sum_us; uint32_t n; } timing_t;

static inline void timing_add(timing_t *t, int64_t us)
{
    if (t->n == 0 || us < t->min_us) t->min_us = us;
    if (t->n == 0 || us > t->max_us) t->max_us = us;
    t->sum_us += us;
    t->n++;
}

static inline int64_t timing_mean(const timing_t *t)
{
    return t->n ? t->sum_us / t->n : 0;
}
