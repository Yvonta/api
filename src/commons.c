#include "commons.h"

#include <limits.h>
#include <stdlib.h>
#include <errno.h>
#include <math.h>

BOOL COMMONS_PARSEFLOAT(const char *str, float *out)
{
    if(str == NULL || *str == '\0' || out == NULL)
    {
        return FALSE;
    }

    errno = 0;
    char *endptr = NULL;
    float val = strtof(str, &endptr);

    // Overflow or underflow (note: underflow sets ERANGE and returns a subnormal/0 float)
    if(errno == ERANGE)
    {
        return FALSE;
    }

    // Ensure at least one valid character was consumed and nothing trailing remains
    if(endptr == str || *endptr != '\0')
    {
        return FALSE;
    }

    // Reject NaN or Inf unless you explicitly want to allow them
    if(!isfinite(val))
    {
        return FALSE;
    }

    *out = val;
    return TRUE;
}

BOOL COMMONS_PARSEINT(const char *str, int *out)
{
    if(str == NULL || *str == '\0' || out == NULL)
    {
        return FALSE;
    }

    errno = 0;
    char *endptr = NULL;
    long val = strtol(str, &endptr, 10); // base 10

    // Check for overflow/underflow
    if(errno == ERANGE || val < INT_MIN || val > INT_MAX)
    {
        return FALSE;
    }

    // Ensure at least one digit was parsed and no trailing characters exist
    if(endptr == str || *endptr != '\0')
    {
        return FALSE;
    }

    *out = (int)val;
    return TRUE;
}

const char *COMMONS_GETENVIROMENTOR(const char *name, const char *default_value)
{
    const char *value = getenv(name);
    return (value != NULL) ? value : default_value;
}
