/*
 * hog.c - codelab step 3: an "AI" thread that wants more CPU than exists.
 * It runs at priority 45 (above the loop) on CPU 0 and never blocks.
 *
 *   ./hog &           # prints its pid and tid; the loop starts missing
 *   ./hog escape &    # same, but after 5 s it sets itself back to plain
 *                     # SCHED_FIFO 45, as a misbehaving runtime might
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <process.h>
#include <sys/neutrino.h>

int main(int argc, char **argv)
{
    int escape = argc > 1 && strcmp(argv[1], "escape") == 0;
    struct sched_param sp = { .sched_priority = 45 };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)0x1);
    printf("hog: pid %d tid %d, spinning at priority 45 on CPU 0\n", getpid(), gettid());
    fflush(stdout);
    volatile uint64_t x = 0;
    time_t t0 = time(NULL);
    for (;;) {
        x++;                   /* stand-in for an inference loop with no end */
        if (escape && (x & 0xffffff) == 0 && time(NULL) - t0 >= 5) {
            pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);   /* "escape" */
            printf("hog: set myself back to SCHED_FIFO 45\n");
            fflush(stdout);
            escape = 0;
        }
    }
}
