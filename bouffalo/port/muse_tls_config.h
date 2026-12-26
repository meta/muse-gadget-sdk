#pragma once
#define MBEDTLS_HAVE_TIME
#define MBEDTLS_HAVE_TIME_DATE
#define MBEDTLS_PLATFORM_TIME_ALT
#define MBEDTLS_PLATFORM_MS_TIME_ALT
#define MBEDTLS_PLATFORM_GMTIME_R_ALT

#if defined(BL616CL)
#include "muse_tls_memory.h"
/* Reserve OCRAM for RTOS/radio resources rather than large TLS records. */
#undef MBEDTLS_PLATFORM_CALLOC_MACRO
#define MBEDTLS_PLATFORM_CALLOC_MACRO muse_tls_calloc
#endif
