/*
 * cmd.c - parse the one-line text commands accepted by /dev/dosewall.
 *
 *   start | stop | reset | crash
 *   rate <mL/h>          0.1 .. 999
 *   vtbi <mL>            0 (unlimited) .. 9999
 *   occlude on|off       simulate a downstream occlusion
 *   storm on|off         patient-motion transients (AI worst case)
 *   ai sporadic|fifo     how the guardian schedules the AI
 *   ai escape            fault injection: the AI raises its own priority
 *   alarm <p>            the copilot reports an occlusion with confidence p
 *
 * SPDX-License-Identifier: MIT
 */
#include "dosewall.h"
#include <stdlib.h>
#include <string.h>

static const char *skip_ws(const char *s) { while (*s == ' ' || *s == '\t') s++; return s; }

static int word_is(const char **s, const char *w)
{
    size_t n = strlen(w);
    if (strncmp(*s, w, n) != 0) return 0;
    char c = (*s)[n];
    if (c && c != ' ' && c != '\t' && c != '\n' && c != '\r') return 0;
    *s = skip_ws(*s + n);
    return 1;
}

static int end_ok(const char *s) { s = skip_ws(s); return *s == 0 || *s == '\n' || *s == '\r'; }

static int on_off(const char *s, int *flag)
{
    if (word_is(&s, "on") && end_ok(s))  { *flag = 1; return 1; }
    if (word_is(&s, "off") && end_ok(s)) { *flag = 0; return 1; }
    return 0;
}

static int number(const char *s, float lo, float hi, float *v)
{
    char *end;
    double d = strtod(s, &end);
    if (end == s || !end_ok(end) || d < lo || d > hi) return 0;
    *v = (float)d;
    return 1;
}

int dw_parse_cmd(const char *line, struct dw_cmd *c)
{
    const char *s = skip_ws(line);
    memset(c, 0, sizeof *c);
    if (word_is(&s, "start") && end_ok(s)) return c->kind = DW_CMD_START;
    if (word_is(&s, "stop") && end_ok(s))  return c->kind = DW_CMD_STOP;
    if (word_is(&s, "reset") && end_ok(s)) return c->kind = DW_CMD_RESET;
    if (word_is(&s, "crash") && end_ok(s)) return c->kind = DW_CMD_CRASH;
    if (word_is(&s, "rate"))    return number(s, 0.1f, 999.0f, &c->value) ? (c->kind = DW_CMD_RATE) : DW_CMD_BAD;
    if (word_is(&s, "vtbi"))    return number(s, 0.0f, 9999.0f, &c->value) ? (c->kind = DW_CMD_VTBI) : DW_CMD_BAD;
    if (word_is(&s, "alarm"))   return number(s, 0.0f, 1.0f, &c->value) ? (c->kind = DW_CMD_ALARM) : DW_CMD_BAD;
    if (word_is(&s, "occlude")) return on_off(s, &c->flag) ? (c->kind = DW_CMD_OCCLUDE) : DW_CMD_BAD;
    if (word_is(&s, "storm"))   return on_off(s, &c->flag) ? (c->kind = DW_CMD_STORM) : DW_CMD_BAD;
    if (word_is(&s, "ai")) {
        if (word_is(&s, "sporadic") && end_ok(s)) { c->flag = DW_AI_SPORADIC; return c->kind = DW_CMD_AI; }
        if (word_is(&s, "fifo") && end_ok(s))     { c->flag = DW_AI_FIFO;     return c->kind = DW_CMD_AI; }
        if (word_is(&s, "escape") && end_ok(s))   return c->kind = DW_CMD_ESCAPE;
    }
    return DW_CMD_BAD;
}
