// Imitacion minima de coreinit/time.h de wut para compilar en la PC (Windows) lo de la consola: un "tick" es un
// milisegundo.
#pragma once
#include <stdint.h>
#include <time.h>
#include <windows.h>

typedef int64_t OSTime;

typedef struct
{
   int32_t tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_msec, tm_usec;
} OSCalendarTime;

static inline OSTime OSGetTime(void)
{
   return (OSTime)GetTickCount64();
}

static inline OSTime OSGetSystemTime(void)
{
   return (OSTime)GetTickCount64();
}

static inline uint64_t OSTicksToMilliseconds(uint64_t t)
{
   return t;
}

static inline uint64_t OSMillisecondsToTicks(uint64_t ms)
{
   return ms;
}

// La fecha de la PC (la consola la da en hora local; tm_year completo y tm_mon de 0 a 11, como wut).
static inline void OSTicksToCalendarTime(OSTime t, OSCalendarTime *c)
{
   (void)t;
   time_t s = time(NULL);
   struct tm l;
   localtime_s(&l, &s);
   c->tm_sec = l.tm_sec;
   c->tm_min = l.tm_min;
   c->tm_hour = l.tm_hour;
   c->tm_mday = l.tm_mday;
   c->tm_mon = l.tm_mon;
   c->tm_year = l.tm_year + 1900;
   c->tm_wday = l.tm_wday;
   c->tm_yday = l.tm_yday;
   c->tm_msec = c->tm_usec = 0;
}
