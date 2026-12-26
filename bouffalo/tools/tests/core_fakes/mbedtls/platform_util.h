#pragma once
#include <stddef.h>
static inline void mbedtls_platform_zeroize(void *data,size_t n)
{volatile unsigned char *p=data;while(n--)*p++=0;}
