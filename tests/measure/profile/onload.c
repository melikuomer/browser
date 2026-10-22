// Linked into the timing build of libbrowser.so only (tests/measure/profile/phases.sh):
// prints timing.h's phase totals when the JVM exits. The product library has no JNI_OnLoad.
#include <dlfcn.h>
#include <jni.h>
#include <stdio.h>
#include <stdlib.h>

#include "timing.h"

static void report(void)
{
    fprintf(stderr, "phases: style %.1f ms in %llu runs, layout %.1f ms in %llu passes; full restyles: %llu marked all, %llu overflow, "
                    "%llu :has, %llu rules/environment\n",
            phase_times.style_ms, (unsigned long long)phase_times.style_runs, phase_times.layout_ms, (unsigned long long)phase_times.layout_runs,
            (unsigned long long)phase_times.full_marked, (unsigned long long)phase_times.full_overflow, (unsigned long long)phase_times.full_has,
            (unsigned long long)phase_times.full_rules);
    fprintf(stderr, "customs: %llu var() lookups walked %llu chain nodes; %llu entries pushed\n", (unsigned long long)phase_times.custom_lookups,
            (unsigned long long)phase_times.custom_nodes_walked, (unsigned long long)phase_times.custom_pushes);
    fprintf(stderr, "innerHTML: %llu sets, %llu bytes\n", (unsigned long long)phase_times.inner_html_sets, (unsigned long long)phase_times.inner_html_bytes);
    fprintf(stderr, "scripts: compile %.1f ms in %llu, cache read %.1f ms in %llu hits, cache write %.1f ms in %llu\n", phase_times.script_compile_ms,
            (unsigned long long)phase_times.script_compiles, phase_times.script_cache_read_ms, (unsigned long long)phase_times.script_cache_hits,
            phase_times.script_cache_write_ms, (unsigned long long)phase_times.script_cache_writes);
    char text[2048];
    timing_report(text, sizeof text);
    fprintf(stderr, "%s", text);
    // Per-binding calls and times for tests/measure/profile/bindings.py, with the load base
    // so it can symbolize the static functions.
    const char *path = getenv("BROWSER_BINDING_OUT");
    if (path) {
        FILE *file = fopen(path, "w");
        Dl_info info;
        if (file && dladdr((void *)report, &info)) {
            fprintf(file, "# base %p\n", info.dli_fbase);
            timing_write_bindings(file);
        }
        if (file)
            fclose(file);
    }
}

#ifdef BROWSER_SAMPLER
void sampler_start(void);
#endif

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *reserved)
{
    (void)vm;
    (void)reserved;
    atexit(report);
#ifdef BROWSER_SAMPLER
    sampler_start();
#endif
    return JNI_VERSION_1_6;
}
