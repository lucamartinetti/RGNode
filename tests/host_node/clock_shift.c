// A clock that can be moved, for the interop runs.
//
//     cc -shared -fPIC -o clock_shift.so clock_shift.c
//     LD_PRELOAD=./clock_shift.so CLOCK_SHIFT_FILE=shift ./host_node ...
//
// What the program reads as the time of day (gettimeofday(), which is where
// the node's Reticulum takes its time from on a host) is the real time plus
// the seconds written in $CLOCK_SHIFT_FILE, read again a few times a second.
// Writing 90000 there is a day and an hour passing at once: routes run out,
// as they do on a board that hears nothing for a day. The other clocks, and
// with them sleeps and timeouts, are left alone.
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static double shift_now(void) {
    static double shift = 0;
    static struct timespec read_at = {0, 0};
    struct timespec now;
    syscall(SYS_clock_gettime, CLOCK_MONOTONIC, &now);
    const double since = (double)(now.tv_sec - read_at.tv_sec) + (double)(now.tv_nsec - read_at.tv_nsec) / 1e9;
    if (read_at.tv_sec == 0 || since > 0.2) {
        read_at = now;
        const char* path = getenv("CLOCK_SHIFT_FILE");
        FILE* file = path ? fopen(path, "r") : NULL;
        if (file) {
            double seconds;
            if (fscanf(file, "%lf", &seconds) == 1) { shift = seconds; }
            fclose(file);
        }
    }
    return shift;
}

int gettimeofday(struct timeval* restrict tv, void* restrict tz) {
    (void)tz;
    struct timespec real;
    if (syscall(SYS_clock_gettime, CLOCK_REALTIME, &real) != 0) { return -1; }
    tv->tv_sec = real.tv_sec + (time_t)shift_now();
    tv->tv_usec = real.tv_nsec / 1000;
    return 0;
}
