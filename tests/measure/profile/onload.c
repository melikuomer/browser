// Linked into the timing build of libbrowser.so only (tests/measure/profile/phases.sh):
// prints timing.h's phase totals when the JVM exits. The product library has no JNI_OnLoad.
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
    char text[2048];
    timing_report(text, sizeof text);
    fprintf(stderr, "%s", text);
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
