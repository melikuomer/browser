// Phase timers for profiling builds only (-DBROWSER_TIMING, tests/measure/profile/): how
// much wall time style computation and layout passes take in a whole run, to split a
// workload's time into JS and the rest. Compiled out of the app and the test builds.
#ifndef BROWSER_TIMING_H
#define BROWSER_TIMING_H

#ifdef BROWSER_TIMING
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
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
    // var() lookups, chain nodes they visited, custom-property entries pushed (#62).
    uint64_t custom_lookups;
    uint64_t custom_nodes_walked;
    uint64_t custom_pushes;
    // innerHTML sets and their input bytes (#62).
    uint64_t inner_html_sets;
    uint64_t inner_html_bytes;
    // Script compiles, bytecode cache reads (hits) and writes (#63, script_cache.c).
    double script_compile_ms;
    uint64_t script_compiles;
    double script_cache_read_ms;
    uint64_t script_cache_hits;
    double script_cache_write_ms;
    uint64_t script_cache_writes;
} PhaseTimes;
#define TIMING_COUNT(field, amount) (phase_times.field += (amount))

extern PhaseTimes phase_times;

static inline double timing_now_ms(void)
{
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6;
}
#define TIMING_START(name) double name = timing_now_ms()
#define TIMING_ADD(name, total, runs) (phase_times.total += timing_now_ms() - (name), phase_times.runs++)

// Exclusive time by phase (m12, item #51 b): a stack of phases, each switch charging the time
// since the last one to the phase on top. JS is entered through QuickJS's public calls
// (JS_Call, JS_Eval, JS_EvalFunction, JS_CallConstructor; quickjs.c, timing build only), a
// binding when QuickJS calls one of the C functions the browser registered
// (timing_register_*), style and layout around their passes. Anything else (the Java shell,
// the JVM, the network) is "outside". QuickJS's own C builtins count as JS.
enum { TIMING_PHASE_OUTSIDE = 0, TIMING_PHASE_JS, TIMING_PHASE_BINDING, TIMING_PHASE_STYLE, TIMING_PHASE_LAYOUT, TIMING_PHASE_COUNT };
void timing_phase_enter(int phase);
void timing_phase_leave(void);
int timing_current_phase(void);
// The C functions the browser gives QuickJS (a JSCFunctionListEntry array, or one function).
void timing_register_function_list(const void *list, int count);
void timing_register_function(const void *function);
// The split so far as text (the app's error log export appends it). Returns its length.
size_t timing_report(char *output, size_t capacity);
// Per-binding calls, self and inclusive ms, one line each (host profile build; onload.c).
void timing_write_bindings(FILE *file);
#define TIMING_PHASE_ENTER(phase) timing_phase_enter(phase)
#define TIMING_PHASE_LEAVE() timing_phase_leave()
#define TIMING_REGISTER_LIST(list, count) timing_register_function_list((list), (count))
#define TIMING_REGISTER_FUNCTION(function) timing_register_function((const void *)(function))
#else
#define TIMING_START(name) ((void)0)
#define TIMING_ADD(name, total, runs) ((void)0)
#define TIMING_COUNT(field, amount) ((void)0)
#define TIMING_PHASE_ENTER(phase) ((void)0)
#define TIMING_PHASE_LEAVE() ((void)0)
#define TIMING_REGISTER_LIST(list, count) ((void)0)
#define TIMING_REGISTER_FUNCTION(function) ((void)0)
#endif

#endif
