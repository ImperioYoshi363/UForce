#include "ajustes.h"

#include "idioma.h"

#include <whb/log.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define CARPETA "fs:/vol/external01/wiiu/uforce" // la misma que la de la sesion (gfn.c)
#define ARCHIVO CARPETA "/ajustes.txt"

static int sIdioma = -1;

void ajustes_cargar(void)
{
   FILE *f = fopen(ARCHIVO, "r");
   if (!f) {
      WHBLogPrint("ajustes: sin ajustes.txt");
      return;
   }
   char l[128];
   while (fgets(l, sizeof(l), f)) {
      char *v = strchr(l, '=');
      if (!v) {
         continue;
      }
      *v++ = 0;
      v[strcspn(v, " \t\r\n")] = 0;
      if (strcmp(l, "idioma") == 0) {
         sIdioma = idioma_de_clave(v);
      }
   }
   fclose(f);
   WHBLogPrintf("ajustes: idioma %s", sIdioma >= 0 ? idioma_clave(sIdioma) : "(el de la consola)");
}

int ajustes_idioma(void)
{
   return sIdioma;
}

static int guardar(void)
{
   mkdir("fs:/vol/external01/wiiu", 0777);
   mkdir(CARPETA, 0777); // por si se usa la app antes de haber iniciado sesion
   FILE *f = fopen(ARCHIVO, "w");
   if (!f) {
      WHBLogPrint("ajustes: no se pudo guardar ajustes.txt en la SD");
      return -1;
   }
   if (sIdioma >= 0) {
      fprintf(f, "idioma=%s\n", idioma_clave(sIdioma));
   }
   if (fclose(f) != 0) {
      WHBLogPrint("ajustes: no se pudo terminar de escribir ajustes.txt");
      return -1;
   }
   return 0;
}

int ajustes_poner_idioma(int i)
{
   sIdioma = i >= 0 && i < NUM_IDIOMAS ? i : IDIOMA_ES;
   return guardar();
}
