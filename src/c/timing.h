// Phase timers for profiling builds only (-DBROWSER_TIMING, tests/measure/profile/): how
// much wall time style computation and layout passes take in a whole run, to split a
// workload's time into JS and the rest. Compiled out of the app and the test builds.
#ifndef BROWSER_TIMING_H
#define BROWSER_TIMING_H

#ifdef BROWSER_TIMING
#include <stdint.h>
#include <time.h>

typedef struct PhaseTimes {
    double style_ms;
    double layout_ms;  // layout passes, the style computation inside them excluded
    uint64_t style_runs;
    uint64_t layout_runs;
    // Why a restyle was full: everything marked stale, too many changed nodes, :has()
    // rules, rules or environment changed.
    uint64_t full_marked;
    uint64_t full_overflow;
    uint64_t full_has;
    uint64_t full_rules;
} PhaseTimes;

extern PhaseTimes phase_times;

static inline double timing_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6;
}
#define TIMING_START(name) double name = timing_now_ms()
#define TIMING_ADD(name, total, runs) (phase_times.total += timing_now_ms() - (name), phase_times.runs++)
#else
#define TIMING_START(name) ((void)0)
#define TIMING_ADD(name, total, runs) ((void)0)
#endif

#endif
