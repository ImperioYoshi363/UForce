#include "ajustes.h"

#include "idioma.h"

#include <whb/log.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CARPETA "fs:/vol/external01/wiiu/uforce" // la misma que la de la sesion (gfn.c)
#define ARCHIVO CARPETA "/ajustes.txt"

static int sIdioma = -1;
static int sKbps = -1, sTwcc = -1; // -1 = no estan en el archivo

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
      } else if (strcmp(l, "kbps") == 0 && atoi(v) >= 1000 && atoi(v) <= 50000) {
         sKbps = atoi(v);
      } else if (strcmp(l, "twcc") == 0 && (strcmp(v, "0") == 0 || strcmp(v, "1") == 0)) {
         sTwcc = atoi(v);
      }
   }
   fclose(f);
   WHBLogPrintf("ajustes: idioma %s, kbps %d, twcc %d (-1 = lo normal)",
                sIdioma >= 0 ? idioma_clave(sIdioma) : "(el de la consola)", sKbps, sTwcc);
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
   if (sKbps > 0) {
      fprintf(f, "kbps=%d\n", sKbps);
   }
   if (sTwcc >= 0) {
      fprintf(f, "twcc=%d\n", sTwcc);
   }
   if (fclose(f) != 0) {
      WHBLogPrint("ajustes: no se pudo terminar de escribir ajustes.txt");
      return -1;
   }
   return 0;
}

int ajustes_kbps(int siFalta)
{
   return sKbps > 0 ? sKbps : siFalta;
}

int ajustes_twcc(int siFalta)
{
   return sTwcc >= 0 ? sTwcc : siFalta;
}

int ajustes_poner_idioma(int i)
{
   sIdioma = i >= 0 && i < NUM_IDIOMAS ? i : IDIOMA_ES;
   return guardar();
}
