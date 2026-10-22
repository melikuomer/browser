// A flat sampling profiler for host C benches (#66), loaded with LD_PRELOAD: this VM has no
// perf, and gprof's call counting moves the numbers it reports (mcount on every call, and
// its 10 ms ticks). A CLOCK_MONOTONIC timer signals the main thread every
// PC_SAMPLER_INTERVAL_US (default 100) and the handler records the interrupted PC; the benches
// are single-threaded and CPU-bound, so wall time is CPU time. At exit it writes the PCs that
// fall in the main executable as offsets from its load address, with counts, to
// $PC_SAMPLER_OUT; pc_sampler.py symbolizes them with addr2line -i, so time inside an inlined
// function is charged to it, not to the function it was inlined into.
//   gcc -O2 -shared -fPIC tests/measure/profile/pc_sampler.c -o pc_sampler.so -lrt
//   PC_SAMPLER_OUT=samples.txt LD_PRELOAD=./pc_sampler.so <bench> ...
#define _GNU_SOURCE
#include <link.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

#define SAMPLE_CAPACITY (1u << 24)

static uintptr_t *samples;
static volatile uint32_t sample_count;
static timer_t timer;
static uintptr_t executable_base;
static uintptr_t executable_end;

static void on_sample(int signal_number, siginfo_t *info, void *context_pointer)
{
    (void)signal_number;
    (void)info;
    ucontext_t *context = context_pointer;
    uint32_t index = sample_count;
    if (index < SAMPLE_CAPACITY) {
        samples[index] = (uintptr_t)context->uc_mcontext.gregs[REG_RIP];
        sample_count = index + 1;
    }
}

// The executable's text: the first program header list dl_iterate_phdr reports is the main
// program's.
static int find_executable(struct dl_phdr_info *info, size_t size, void *data)
{
    (void)size;
    (void)data;
    for (int index = 0; index < info->dlpi_phnum; index++) {
        const ElfW(Phdr) *header = &info->dlpi_phdr[index];
        if (header->p_type == PT_LOAD && (header->p_flags & PF_X)) {
            executable_base = info->dlpi_addr;
            executable_end = info->dlpi_addr + header->p_vaddr + header->p_memsz;
        }
    }
    return 1;
}

static int by_address(const void *left, const void *right)
{
    uintptr_t a = *(const uintptr_t *)left;
    uintptr_t b = *(const uintptr_t *)right;
    return (a > b) - (a < b);
}

__attribute__((constructor)) static void sampler_start(void)
{
    samples = malloc(SAMPLE_CAPACITY * sizeof *samples);
    if (!samples)
        return;
    dl_iterate_phdr(find_executable, NULL);
    struct sigaction action;
    memset(&action, 0, sizeof action);
    action.sa_sigaction = on_sample;
    action.sa_flags = SA_SIGINFO | SA_RESTART;
    sigaction(SIGRTMIN + 6, &action, NULL);
    struct sigevent event;
    memset(&event, 0, sizeof event);
    event.sigev_notify = SIGEV_THREAD_ID;
    event.sigev_signo = SIGRTMIN + 6;
    event._sigev_un._tid = (pid_t)syscall(SYS_gettid);
    if (timer_create(CLOCK_MONOTONIC, &event, &timer) != 0)
        return;
    const char *interval_text = getenv("PC_SAMPLER_INTERVAL_US");
    long interval = interval_text ? atol(interval_text) : 100;
    struct itimerspec period = {{0, interval * 1000}, {0, interval * 1000}};
    timer_settime(timer, 0, &period, NULL);
}

__attribute__((destructor)) static void sampler_stop(void)
{
    if (!samples)
        return;
    timer_delete(timer);
    const char *path = getenv("PC_SAMPLER_OUT");
    FILE *file = fopen(path ? path : "pc_samples.txt", "w");
    if (!file)
        return;
    uint32_t count = sample_count;
    qsort(samples, count, sizeof *samples, by_address);
    uint64_t outside = 0;
    fprintf(file, "# samples %u\n", count);
    for (uint32_t index = 0; index < count;) {
        uint32_t next = index;
        while (next < count && samples[next] == samples[index])
            next++;
        uintptr_t pc = samples[index];
        if (pc >= executable_base && pc < executable_end)
            fprintf(file, "%lx %u\n", (unsigned long)(pc - executable_base), next - index);
        else
            outside += next - index;
        index = next;
    }
    fprintf(file, "# outside the executable %llu\n", (unsigned long long)outside);
    fclose(file);
}
