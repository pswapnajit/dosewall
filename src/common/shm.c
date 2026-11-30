/*
 * shm.c - open/create the shared "/dosewall" object.
 * SPDX-License-Identifier: MIT
 */
#include "dosewall.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

const char *dw_state_name(int s)
{
    switch (s) {
    case DW_STOPPED:         return "STOPPED";
    case DW_INFUSING:        return "INFUSING";
    case DW_ALARM_OCCLUSION: return "OCCLUSION";
    case DW_FAILSAFE:        return "FAILSAFE";
    default:                 return "?";
    }
}

struct dw_shm *dw_shm_open(int create)
{
    int fd = shm_open(DW_SHM_NAME, O_RDWR | (create ? O_CREAT : 0), 0666);
    if (fd < 0) return NULL;
    struct stat st;
    int fresh = 0;
    if (fstat(fd, &st) == 0 && st.st_size < (off_t)sizeof(struct dw_shm)) {
        if (!create || ftruncate(fd, sizeof(struct dw_shm)) != 0) { close(fd); return NULL; }
        fresh = 1;
    }
    void *p = mmap(NULL, sizeof(struct dw_shm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) return NULL;
    struct dw_shm *s = p;
    if (fresh || s->magic != DW_MAGIC || s->version != DW_VERSION) {
        if (!create) { munmap(p, sizeof *s); return NULL; }
        memset(s, 0, sizeof *s);
        s->magic = DW_MAGIC;
        s->version = DW_VERSION;
        s->boot_ns = dw_now_ns();
        s->ctl.period_us = DW_PERIOD_US;
        s->ctl.deadline_us = DW_DEADLINE_US;
        s->ctl.threshold_mmhg = 300.0f;
        s->ctl.rate_set_mlh = 100.0f;
        s->cmd.rate_req = 100.0f;
        plant_init(&s->plant, (uint64_t)s->boot_ns);
        s->cmd.ai_policy = DW_AI_SPORADIC;
    }
    return s;
}
