// Se incluye antes que todo (-include) al compilar en la PC lo de la consola.
#pragma once
#include <direct.h>
#include <io.h>
#include <malloc.h>
#include <stdlib.h>
#include <sys/stat.h>
#define memalign(alineacion, n) malloc(n)
// newlib (la consola) tiene mkdir(ruta, modo); Windows solo mkdir(ruta)
#define mkdir(ruta, modo) _mkdir(ruta)
#include <time.h>
// newlib tiene gmtime_r; la de Windows es gmtime_s (con los argumentos al reves)
#ifndef gmtime_r
static inline struct tm *gmtime_r_pc(const time_t *t, struct tm *r)
{
   return gmtime_s(r, t) == 0 ? r : NULL;
}
#define gmtime_r gmtime_r_pc
#endif
