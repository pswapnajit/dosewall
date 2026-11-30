/*
 * hog.c - codelab step 3: an "AI" thread that wants more CPU than exists.
 * It runs at priority 45 (above the loop) on CPU 0 and never blocks.
 *
 *   ./hog &           # prints its pid and tid; the loop starts missing
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <process.h>
#include <sys/neutrino.h>

int main(void)
{
    struct sched_param sp = { .sched_priority = 45 };
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
    ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)0x1);
    printf("hog: pid %d tid %d, spinning at priority 45 on CPU 0\n", getpid(), gettid());
    fflush(stdout);
    volatile uint64_t x = 0;
    for (;;) x++;              /* stand-in for an inference loop with no end */
}
