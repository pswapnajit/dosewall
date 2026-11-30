/*
 * vmidle - keep a QEMU vCPU from halting (QEMU targets only).
 *
 * On a virtual machine, a vCPU that executes HLT is descheduled by the
 * host, and waking it for the next timer interrupt occasionally takes
 * milliseconds on a shared cloud host. We measured this on QNX OS 8.0 in
 * QEMU/KVM: with the core idle, about 1 in 10,000 control periods was
 * released several ms late; with the core busy, never (results/).
 *
 * Real-time KVM guests avoid it by polling instead of halting (Linux:
 * idle=poll). vmidle is the same idea for a QNX guest: one thread at
 * priority 1, the lowest application priority, spinning on the given
 * CPUs. It runs only when nothing else on that CPU is ready, so it never
 * delays real work. Not needed, and not installed, on real hardware.
 *
 *   vmidle [runmask]      default 0x1 (CPU 0, where the control loop runs)
 *
 * SPDX-License-Identifier: MIT
 */
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/neutrino.h>

int main(int argc, char **argv)
{
    uintptr_t mask = argc > 1 ? (uintptr_t)strtoul(argv[1], NULL, 0) : 0x1;
    struct sched_param sp = { .sched_priority = 1 };
    if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp) != 0) perror("vmidle: setschedparam");
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)mask) == -1) perror("vmidle: runmask");
    for (;;) {
#if defined(__x86_64__)
        __asm__ __volatile__("pause");     /* spin-wait hint; never HLT */
#elif defined(__aarch64__)
        __asm__ __volatile__("yield");     /* never WFI */
#endif
    }
}
