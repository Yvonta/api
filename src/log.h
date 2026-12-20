#pragma once

/*
 * log - stderr logging in the shape of Axon's log.h: one global
 * instance, messages through the E(...) macro. Only internal
 * numeric ids are ever logged here - never credentials, tokens
 * or session ids (design 2.4: never logged, anywhere).
 */

typedef struct {
    int dummy;
} LOG;

extern LOG *logmain;

#define E(...) LOG_MSG(logmain, __VA_ARGS__)

LOG *LOG_CREATE(void);
void LOG_DESTROY(LOG *v);
void LOG_MSG(LOG *v, const char *format, ...);
