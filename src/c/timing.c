// Phase accounting for profiling builds (-DBROWSER_TIMING): see timing.h. Compiled into every
// build, empty unless that define is set; the app's timing variant (scripts/build.sh --variant
// timing) and the host's tests/measure/profile/phases.sh are the two users.
#include "timing.h"

#ifdef BROWSER_TIMING
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "quickjs.h"


// ---- phase accounting (timing.h) -----------------------------------------------------------
// One thread runs JS here (the JS thread); layout calls from the UI thread would mix in, but
// SiteProbe drives everything from one thread.

static int phase_stack[4096];
static int phase_depth;
static double phase_switched;
static double phase_ms[TIMING_PHASE_COUNT];
static unsigned long long phase_entries[TIMING_PHASE_COUNT];

static void phase_charge(void)
{
    double now = timing_now_ms();
    if (phase_switched > 0)
        phase_ms[phase_stack[phase_depth]] += now - phase_switched;
    phase_switched = now;
}

void timing_phase_enter(int phase)
{
    phase_charge();
    if (phase_depth + 1 < (int)(sizeof phase_stack / sizeof phase_stack[0]))
        phase_depth++;
    phase_stack[phase_depth] = phase;
    phase_entries[phase]++;
}

// The phase on top right now: the host sampler (tests/measure/profile/sampler.c) reads it
// from its signal handler to keep only samples taken inside JS. A plain int load.
int timing_current_phase(void)
{
    return phase_stack[phase_depth];
}

void timing_phase_leave(void)
{
    phase_charge();
    if (phase_depth > 0)
        phase_depth--;
}

// The browser's C functions, sorted, so QuickJS's C call can tell a binding from a builtin.
static const void **bindings;
static int binding_count;
static int binding_capacity;

void timing_register_function(const void *function)
{
    int low = 0;
    int high = binding_count;
    while (low < high) {
        int middle = (low + high) / 2;
        if (bindings[middle] < function)
            low = middle + 1;
        else
            high = middle;
    }
    if (low < binding_count && bindings[low] == function)
        return;
    if (binding_count == binding_capacity) {
        binding_capacity = binding_capacity ? binding_capacity * 2 : 256;
        bindings = realloc(bindings, (size_t)binding_capacity * sizeof *bindings);
    }
    memmove(bindings + low + 1, bindings + low, (size_t)(binding_count - low) * sizeof *bindings);
    bindings[low] = function;
    binding_count++;
}

void timing_register_function_list(const void *list, int count)
{
    const JSCFunctionListEntry *entries = list;
    for (int index = 0; index < count; index++) {
        if (entries[index].def_type == JS_DEF_CFUNC)
            timing_register_function((const void *)entries[index].u.func.cfunc.generic);
        else if (entries[index].def_type == JS_DEF_CGETSET || entries[index].def_type == JS_DEF_CGETSET_MAGIC) {
            if (entries[index].u.getset.get.generic)
                timing_register_function((const void *)entries[index].u.getset.get.generic);
            if (entries[index].u.getset.set.generic)
                timing_register_function((const void *)entries[index].u.getset.set.generic);
        }
    }
}

// quickjs.c's hooks (browser patch, timing build only).
int browser_timing_c_call_enter(void *function)
{
    int low = 0;
    int high = binding_count;
    while (low < high) {
        int middle = (low + high) / 2;
        if (bindings[middle] < (const void *)function)
            low = middle + 1;
        else
            high = middle;
    }
    if (low >= binding_count || bindings[low] != (const void *)function)
        return 0;
    timing_phase_enter(TIMING_PHASE_BINDING);
    return 1;
}

void browser_timing_js_enter(void)
{
    timing_phase_enter(TIMING_PHASE_JS);
}

void browser_timing_leave(void)
{
    timing_phase_leave();
}


size_t timing_report(char *output, size_t capacity)
{
    phase_charge();
    static const char *const names[TIMING_PHASE_COUNT] = {"outside", "js", "bindings", "style", "layout"};
    double inside = phase_ms[TIMING_PHASE_JS] + phase_ms[TIMING_PHASE_BINDING] + phase_ms[TIMING_PHASE_STYLE] + phase_ms[TIMING_PHASE_LAYOUT];
    size_t used = 0;
    int written = snprintf(output, capacity, "split since start:");
    used = written > 0 ? (size_t)written : 0;
    for (int phase = 0; phase < TIMING_PHASE_COUNT && used < capacity; phase++) {
        written = snprintf(output + used, capacity - used, " %s %.1f ms (%llu entries)%s", names[phase], phase_ms[phase], phase_entries[phase],
                           phase + 1 < TIMING_PHASE_COUNT ? "," : "");
        used += written > 0 ? (size_t)written : 0;
    }
    if (used < capacity && inside > 0) {
        written = snprintf(output + used, capacity - used,
                           "\nsplit of engine time: js %.1f %%, bindings %.1f %%, style %.1f %%, layout %.1f %% of %.1f ms (%d registered bindings)\n"
                           "style %.1f ms in %llu runs, layout %.1f ms in %llu passes\n",
                           100 * phase_ms[TIMING_PHASE_JS] / inside, 100 * phase_ms[TIMING_PHASE_BINDING] / inside, 100 * phase_ms[TIMING_PHASE_STYLE] / inside,
                           100 * phase_ms[TIMING_PHASE_LAYOUT] / inside, inside, binding_count, phase_times.style_ms,
                           (unsigned long long)phase_times.style_runs, phase_times.layout_ms, (unsigned long long)phase_times.layout_runs);
        used += written > 0 ? (size_t)written : 0;
    }
    return used < capacity ? used : capacity - 1;
}
#else
typedef int timing_build_not_selected;
#endif
