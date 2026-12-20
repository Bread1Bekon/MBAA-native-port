// Sampling profiler for the Linux builds: MBAA_PROF=<file> samples the program counter of whichever thread is burning
// CPU (ITIMER_PROF, 1 kHz) from frame MBAA_PROF_FROM on, and writes "offset-in-executable count" lines at exit.
// Resolve with tools/prof_report.py. Not built for Switch (see nx_prof in recomp_rt/nx_compat.c).
#if !defined(__SWITCH__) && defined(__x86_64__)
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <ucontext.h>
#include <link.h>
#define NS (1u << 22)
static unsigned long *samples; static volatile unsigned nsamp; static volatile int prof_on;
static const char *prof_path;
static void on_prof(int sig, siginfo_t *si, void *uc) {
    (void)sig; (void)si;
    if (!prof_on) return;
    unsigned i = __atomic_fetch_add(&nsamp, 1, __ATOMIC_RELAXED);
    if (i < NS) samples[i] = (unsigned long)((ucontext_t *)uc)->uc_mcontext.gregs[REG_RIP];
}
void prof_frame(unsigned frame) {
    static int init; static unsigned from;
    if (!init) {
        init = 1;
        prof_path = getenv("MBAA_PROF");
        if (!prof_path) return;
        from = getenv("MBAA_PROF_FROM") ? (unsigned)atoi(getenv("MBAA_PROF_FROM")) : 0;
        samples = malloc(NS * sizeof *samples);
        struct sigaction sa = {0}; sa.sa_sigaction = on_prof; sa.sa_flags = SA_SIGINFO | SA_RESTART;
        sigaction(SIGPROF, &sa, NULL);
        struct itimerval it = {{0, 1000}, {0, 1000}};
        setitimer(ITIMER_PROF, &it, NULL);
    }
    if (prof_path && frame >= from) prof_on = 1;
}
static int cmp_ul(const void *a, const void *b) { unsigned long x = *(const unsigned long *)a, y = *(const unsigned long *)b; return x < y ? -1 : x > y; }
void prof_dump(void) {
    if (!prof_path || !samples) return;
    prof_on = 0;
    unsigned n = nsamp < NS ? nsamp : NS;
    extern char __executable_start[], _end[];
    unsigned long lo = (unsigned long)__executable_start, hi = (unsigned long)_end;
    FILE *f = fopen(prof_path, "w"); if (!f) return;
    qsort(samples, n, sizeof *samples, cmp_ul);
    unsigned long other = 0;
    for (unsigned i = 0; i < n;) {
        unsigned j = i; while (j < n && samples[j] == samples[i]) j++;
        if (samples[i] >= lo && samples[i] < hi) fprintf(f, "%lx %u\n", samples[i] - lo, j - i); else other += j - i;
        i = j;
    }
    fprintf(f, "other %lu\ntotal %u\n", other, n);
    fclose(f);
}
#else
void prof_frame(unsigned frame) { (void)frame; }
void prof_dump(void) {}
#endif
