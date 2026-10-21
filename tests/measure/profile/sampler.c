// A sampling profiler for the host profile build (tests/measure/profile/sample.sh), since this
// VM has no perf (not installed, perf_event_paranoid 3). Linked into that libbrowser.so only.
//
// At library load a CLOCK_MONOTONIC timer fires every SAMPLE_INTERVAL_US and sends SIGRTMIN+5
// to the loading thread alone (SIGEV_THREAD_ID). Not the thread's CPU clock: CPU-time timers
// are only checked at scheduler ticks here (the first run got 1 sample per ~10 ms instead
// of per 250 us); wall time is fine because samples outside the JS phase are dropped. SiteProbe
// loads the library and drives JS from one thread, so that is the JS thread. The handler
// keeps a sample only while timing.c's phase is JS, so the profile covers exactly the "js"
// share of the m12 split: the PC and up to SAMPLE_DEPTH return addresses from the frame-
// pointer chain (the build uses -fno-omit-frame-pointer). A real-time signal because the
// JVM owns SIGPROF's neighbourhood; it does not touch SIGRTMIN+5.
//
// At exit the samples go to $BROWSER_SAMPLE_OUT as text: one line per sample, addresses as
// offsets into libbrowser.so ("-" for an address outside it), for sample.py to symbolize.
#include <dlfcn.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <pthread.h>

#include "timing.h"

#define SAMPLE_INTERVAL_US 250
#define SAMPLE_DEPTH 6
#define SAMPLE_CAPACITY (1u << 20)

static uintptr_t samples[SAMPLE_CAPACITY][SAMPLE_DEPTH + 1];
static volatile uint32_t sample_count;
static uint64_t dropped_outside_js;
static uintptr_t library_base;
static uintptr_t library_end;
static uintptr_t stack_low;
static uintptr_t stack_high;

// Which phase's samples to keep: BROWSER_SAMPLE_PHASE=js (default), binding, style, layout.
static int kept_phase = TIMING_PHASE_JS;

static void on_sample(int signal_number, siginfo_t *info, void *context)
{
    (void)signal_number;
    (void)info;
    if (timing_current_phase() != kept_phase) {
        dropped_outside_js++;
        return;
    }
    uint32_t index = sample_count;
    if (index >= SAMPLE_CAPACITY)
        return;
    ucontext_t *user = context;
    uintptr_t pc = (uintptr_t)user->uc_mcontext.gregs[REG_RIP];
    uintptr_t frame = (uintptr_t)user->uc_mcontext.gregs[REG_RBP];
    samples[index][0] = pc;
    for (int depth = 1; depth <= SAMPLE_DEPTH; depth++) {
        // A frame pointer outside this thread's stack ends the walk (a function built without
        // one, or the JVM's frames).
        if (frame < stack_low || frame + 16 > stack_high || (frame & 7) != 0) {
            samples[index][depth] = 0;
            continue;
        }
        uintptr_t *slot = (uintptr_t *)frame;
        samples[index][depth] = slot[1];
        uintptr_t next = slot[0];
        if (next <= frame) {
            frame = 0;
            continue;
        }
        frame = next;
    }
    sample_count = index + 1;
}

static void write_samples(void)
{
    const char *path = getenv("BROWSER_SAMPLE_OUT");
    if (!path)
        return;
    FILE *file = fopen(path, "w");
    if (!file)
        return;
    fprintf(file, "# interval_us %d samples %u dropped_outside_js %llu\n", SAMPLE_INTERVAL_US, sample_count, (unsigned long long)dropped_outside_js);
    for (uint32_t index = 0; index < sample_count; index++) {
        for (int depth = 0; depth <= SAMPLE_DEPTH; depth++) {
            uintptr_t address = samples[index][depth];
            // Outside the library: the absolute address with an '@', resolved by sample.py
            // through the maps copy below (libc's memcpy and friends show up by name).
            if (address >= library_base && address < library_end)
                fprintf(file, depth ? " %lx" : "%lx", (unsigned long)(address - library_base));
            else if (address)
                fprintf(file, depth ? " @%lx" : "@%lx", (unsigned long)address);
            else
                fprintf(file, depth ? " -" : "-");
        }
        fputc('\n', file);
    }
    fclose(file);
    char maps_path[4096];
    snprintf(maps_path, sizeof maps_path, "%s.maps", path);
    FILE *maps = fopen("/proc/self/maps", "r");
    FILE *copy = fopen(maps_path, "w");
    if (maps && copy) {
        char line[1024];
        while (fgets(line, sizeof line, maps))
            fputs(line, copy);
    }
    if (maps)
        fclose(maps);
    if (copy)
        fclose(copy);
}

// Called from JNI_OnLoad (onload.c) on the thread that loads the library.
void sampler_start(void)
{
    if (!getenv("BROWSER_SAMPLE_OUT"))
        return;
    const char *phase = getenv("BROWSER_SAMPLE_PHASE");
    if (phase && strcmp(phase, "binding") == 0)
        kept_phase = TIMING_PHASE_BINDING;
    else if (phase && strcmp(phase, "style") == 0)
        kept_phase = TIMING_PHASE_STYLE;
    else if (phase && strcmp(phase, "layout") == 0)
        kept_phase = TIMING_PHASE_LAYOUT;
    Dl_info info;
    if (dladdr((void *)sampler_start, &info) && info.dli_fbase) {
        library_base = (uintptr_t)info.dli_fbase;
        library_end = library_base + (64u << 20);  // generous: the .so is ~4 MB
    }
    pthread_attr_t attributes;
    void *stack_address;
    size_t stack_size;
    if (pthread_getattr_np(pthread_self(), &attributes) == 0) {
        pthread_attr_getstack(&attributes, &stack_address, &stack_size);
        stack_low = (uintptr_t)stack_address;
        stack_high = stack_low + stack_size;
        pthread_attr_destroy(&attributes);
    }
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_sigaction = on_sample;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&action.sa_mask);
    sigaction(SIGRTMIN + 5, &action, NULL);
    clockid_t clock = CLOCK_MONOTONIC;
    struct sigevent event;
    memset(&event, 0, sizeof event);
    event.sigev_notify = SIGEV_THREAD_ID;
    event.sigev_signo = SIGRTMIN + 5;
    event._sigev_un._tid = (pid_t)syscall(SYS_gettid);
    timer_t timer;
    if (timer_create(clock, &event, &timer) != 0) {
        perror("sampler timer_create");
        return;
    }
    struct itimerspec interval = {{0, SAMPLE_INTERVAL_US * 1000}, {0, SAMPLE_INTERVAL_US * 1000}};
    timer_settime(timer, 0, &interval, NULL);
    atexit(write_samples);
    fprintf(stderr, "sampler: every %d us (monotonic) -> %s\n", SAMPLE_INTERVAL_US, getenv("BROWSER_SAMPLE_OUT"));
}
