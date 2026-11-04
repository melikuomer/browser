// #165: a PC sampler for the replay harness, LD_PRELOAD into the browser (this VM has no perf).
// ITIMER_PROF (process CPU time) every 1 ms: the kernel delivers SIGPROF to a running thread, so
// samples follow CPU; resolution is the scheduler tick, ~3.5 ms here. Each sample is a tid and a PC.
// The harness calls sampler_flush (found with dlsym) before BROWSER_QUIT_AFTER_COUNT exits; the
// output is SAMPLER_OUT and SAMPLER_OUT.maps, for symbolize.py.
#define _GNU_SOURCE
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <ucontext.h>
#include <unistd.h>
#define MAX_SAMPLES (1u << 20)
static uint64_t pcs[MAX_SAMPLES];
static uint32_t tids[MAX_SAMPLES];
static volatile uint32_t count;
static void on_prof(int signal_number, siginfo_t *info, void *context)
{
    (void)signal_number;
    (void)info;
    ucontext_t *uc = context;
    uint32_t index = __atomic_fetch_add(&count, 1, __ATOMIC_RELAXED);
    if (index >= MAX_SAMPLES)
        return;
    pcs[index] = (uint64_t)uc->uc_mcontext.gregs[REG_RIP];
    tids[index] = (uint32_t)syscall(SYS_gettid);
}
void sampler_flush(void)
{
    const char *path = getenv("SAMPLER_OUT");
    if (!path)
        return;
    struct itimerval off;
    memset(&off, 0, sizeof off);
    setitimer(ITIMER_PROF, &off, NULL);
    FILE *f = fopen(path, "w");
    uint32_t n = count < MAX_SAMPLES ? count : MAX_SAMPLES;
    for (uint32_t i = 0; i < n; i++)
        fprintf(f, "%u %llx\n", tids[i], (unsigned long long)pcs[i]);
    fclose(f);
    char maps_path[4096];
    snprintf(maps_path, sizeof maps_path, "%s.maps", path);
    FILE *in = fopen("/proc/self/maps", "r");
    FILE *out = fopen(maps_path, "w");
    char line[4096];
    while (fgets(line, sizeof line, in))
        fputs(line, out);
    fclose(in);
    fclose(out);
}
__attribute__((constructor)) static void start(void)
{
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_sigaction = on_prof;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGPROF, &action, NULL);
    struct itimerval every;
    every.it_interval.tv_sec = 0;
    every.it_interval.tv_usec = 1000;
    every.it_value = every.it_interval;
    setitimer(ITIMER_PROF, &every, NULL);
}
