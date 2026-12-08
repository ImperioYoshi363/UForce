// Imitacion de whb/log.h de wut para la PC: el registro sale por stderr, con la hora.
#pragma once
#include <stdarg.h>
#include <stdio.h>
#include <windows.h>

static inline void WHBLogPrint(const char *s)
{
   fprintf(stderr, "[%7.3f] %s\n", (double)(GetTickCount64() % 10000000ull) / 1000.0, s);
   fflush(stderr);
}

static inline void __attribute__((format(printf, 1, 2))) WHBLogPrintf(const char *fmt, ...)
{
   char l[1024];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(l, sizeof(l), fmt, ap);
   va_end(ap);
   WHBLogPrint(l);
}
