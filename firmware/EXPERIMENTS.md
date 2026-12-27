# Timing experiments

Commands run from the repository root, in a terminal where ESP-IDF is loaded.
Replace `PORT` with the board's port. Let each run last 2 minutes before reading `/stats`.

## 1. Drift: `vTaskDelay` against `vTaskDelayUntil`

Edit the two defines at the top of `main/pipeline.c`, then
`idf.py -C firmware -p PORT flash monitor`.

| `FIXED_RATE` | `EXTRA_WORK_MS` | Expected `period_us` mean | Measured |
| --- | --- | --- | --- |
| 1 | 0 | 1,000,000 | 999,999 |
| 0 | 0 | about 1,000,000, the work hides inside one tick | |
| 0 | 25 | about 1,020,000 | |
| 1 | 25 | 1,000,000 | |

Why 1,020,000 and not 1,025,000? A tick is 10 ms. After 25 ms of work the
system clock has moved 2 whole ticks, and `vTaskDelay` counts 100 ticks from there.

Set the defines back to 1 and 0 when done.

## 2. Lost camera frames: `EV-EOF-OVF`

The camera interrupt sends events to the driver's task through a short queue.
When the task is late the queue overflows and the frame is dropped. The log
prints one line per 100 drops.

Guess to test: the driver's task competes with WiFi, both on core 0. This build
moves it to core 1, with its own build folder and settings:

```bash
idf.py -C firmware -B firmware/build_core1 \
  -D SDKCONFIG=build_core1/sdkconfig \
  -D SDKCONFIG_DEFAULTS="sdkconfig.defaults;sdkconfig.camera_core1" \
  -p PORT flash monitor
```

| Camera task on | `EV-EOF-OVF` lines per minute | `period_us` min / max | `work_us` max |
| --- | --- | --- | --- |
| core 0 (normal build) | 3 to 4 | 999,267 / 1,000,734 | 6,440 |
| core 1 | | | |

The possible price: on core 1 the driver's task has a higher priority than ours,
so it can interrupt them. Watch jitter and `work_us` as well as the lost frames.
