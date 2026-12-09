/* KallistiOS ##version##

   clock_gettime.c
   Copyright (C) 2023, 2024 Falco Girgis
*/

#include <kos/thread.h>

#include <kos/rtc.h>
#include <kos/timer.h>

#include <time.h>
#include <errno.h>
#include <assert.h>
#include <stdlib.h>

int clock_getcpuclockid(pid_t pid, clockid_t *clock_id) {
    /* pid of 0 means the current process,
       and we only support a single process. */
    if(pid != 0 && pid != thd_get_id(NULL))
        return ESRCH;

    assert(clock_id);

    *clock_id = CLOCK_PROCESS_CPUTIME_ID;

    return 0;
}

int clock_getres(clockid_t clk_id, struct timespec *ts) {
    switch(clk_id) {
        /* Backed by the nanosecond resolution */
        case CLOCK_REALTIME:
        case CLOCK_MONOTONIC:
            if(ts) {
                ts->tv_sec = 0;
                ts->tv_nsec = 1;
            }

            return 0;

        /* Backed by the millisecond resolution */
        case CLOCK_PROCESS_CPUTIME_ID:
        case CLOCK_THREAD_CPUTIME_ID:
            if(!ts) {
                ts->tv_sec = 0;
                ts->tv_nsec = 1000000;
            }

            return 0;

        default:
            errno = EINVAL;
            return -1;
    }
}

int clock_gettime(clockid_t clk_id, struct timespec *ts) {
    lldiv_t  div_result;
    uint32_t secs, nsecs, secs_offset=0;

    if(!ts) {
        errno = EFAULT;
        return -1;
    }

    switch(clk_id) {
        /* Use the nanosecond resolution boot time
           + RTC bios time */
        case CLOCK_REALTIME:
            secs_offset = rtc_boot_time();
            /* fall through */

        /* Use the nanosecond resolution boot time */
        case CLOCK_MONOTONIC:
            timer_ns_gettime(&secs, &nsecs);
            ts->tv_sec = secs + secs_offset;
            ts->tv_nsec = nsecs;
            return 0;

        /* Use the sum of all kthread-specific CPU time counters (in ms) */
        case CLOCK_PROCESS_CPUTIME_ID:
            div_result = lldiv(thd_get_total_cpu_time(), 1000);
            ts->tv_sec = div_result.quot;
            ts->tv_nsec = div_result.rem * 1000000;
            return 0;

        /* Use the kthread-specific CPU time counters (in ms) */
        case CLOCK_THREAD_CPUTIME_ID:
            div_result = lldiv(thd_get_cpu_time(thd_get_current()), 1000);
            ts->tv_sec = div_result.quot;
            ts->tv_nsec = div_result.rem * 1000000;
            return 0;

        default:
            errno = EINVAL;
            return -1;
    }
}

int clock_settime(clockid_t clk_id, const struct timespec *ts) {
    switch(clk_id) {
        case CLOCK_REALTIME:
            if(!ts) {
                errno = EFAULT;
                return -1;
            }

            if(ts->tv_sec < 0 || ts->tv_nsec < 0 || ts->tv_nsec >= 1000000000L) {
                errno = EINVAL;
                return -1;
            }

            return rtc_set_unix_secs(ts->tv_sec);

        default:
            errno = EINVAL;
            return -1;
    }
}
