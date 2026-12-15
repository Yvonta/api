#pragma once

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#else
#ifndef __cplusplus
typedef _Float32  float32_t;
typedef _Float64  float64_t;
#endif
#endif

typedef short BOOL;
typedef int CRESULT;
#define TRUE 1
#define FALSE 0
#define CFAILED 1
#define CSUCCESS 0


BOOL COMMONS_PARSEFLOAT(const char *str, float *out);
BOOL COMMONS_PARSEINT(const char *str, int *out);
const char *COMMONS_GETENVIROMENTOR(const char *name, const char *default_value);
