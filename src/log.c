#include "log.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

LOG *logmain = NULL;

LOG *LOG_CREATE(void)
{
    LOG *v = (LOG *)calloc(1, sizeof(LOG));
    logmain = v;
    return v;
}

void LOG_DESTROY(LOG *v)
{
    if (!v) return;
    if (logmain == v) logmain = NULL;
    free(v);
}

void LOG_MSG(LOG *v, const char *format, ...)
{
    (void)v;
    char timestamp[32];
    time_t now = time(NULL);
    struct tm tmv;
    gmtime_r(&now, &tmv);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tmv);
    fprintf(stderr, "[%s] ", timestamp);
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fprintf(stderr, "\n");
    fflush(stderr);
}
