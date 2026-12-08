#include "caratulas.h"

#include "imagen.h"
#include "plat_wiiu.h"
#include "red.h"

#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <whb/log.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CARPETA_APP "fs:/vol/external01/wiiu/uforce"
#define CARPETA     CARPETA_APP "/caratulas"
#define RANURAS     48     // caratulas en memoria (~115 KB cada una en la GPU); en pantalla caben 14
#define CREAR_POR_CUADRO 2 // subir a la GPU pocas por cuadro para no trabar la pantalla
#define REINTENTO_MS 30000 // una que fallo se vuelve a intentar despues de esto
#define PILA (256 * 1024)
#define MAGIA "GUC1"       // cache: "GUC1", ancho, alto (u16 big endian) y luego Y + UV

enum
{
   VACIA,
   PEDIDA,
   CARGANDO, // el hilo la esta bajando: no se toca
   DECODIFICADA,
   LISTA,
   FALLO,
};

typedef struct
{
   int estado;
   char pid[24];
   char uri[200];
   uint32_t uso;     // ultimo cuadro en que se pidio
   uint64_t falloMs;
   ImagenNV12 nv12;  // DECODIFICADA
   GpuImagen *img;   // LISTA
} Ranura;

static Ranura sR[RANURAS];
static OSMutex sMutex;
static OSThread *sHilo;
static uint8_t *sPila;
static volatile int sSalir, sPausa;
static uint32_t sCuadro = 1;
static int sCreadas;
static int sBajadas, sDelCache, sFallos; // para el registro

static uint64_t ahora_ms(void)
{
   return OSTicksToMilliseconds(OSGetTime());
}

// ---------------------------------------------------------------- hilo

static void ruta_cache(char *r, size_t n, const char *pid)
{
   snprintf(r, n, "%s/%s.nv12", CARPETA, pid);
}

static int leer_cache(const char *pid, ImagenNV12 *im)
{
   char ruta[160];
   ruta_cache(ruta, sizeof(ruta), pid);
   FILE *f = fopen(ruta, "rb");
   if (!f) {
      return -1;
   }
   uint8_t cab[8];
   int ok = fread(cab, 1, 8, f) == 8 && memcmp(cab, MAGIA, 4) == 0
            && ((cab[4] << 8) | cab[5]) == CARATULA_ANCHO && ((cab[6] << 8) | cab[7]) == CARATULA_ALTO
            && imagen_reservar(im, CARATULA_ANCHO, CARATULA_ALTO) == 0;
   size_t bytes = (size_t)CARATULA_ANCHO * CARATULA_ALTO * 3 / 2;
   if (ok && fread(im->y, 1, bytes, f) != bytes) {
      imagen_liberar(im);
      ok = 0;
   }
   fclose(f);
   if (!ok) {
      remove(ruta); // vieja o cortada: se baja otra vez
   }
   return ok ? 0 : -1;
}

static void guardar_cache(const char *pid, const ImagenNV12 *im)
{
   char ruta[160], tmp[168];
   ruta_cache(ruta, sizeof(ruta), pid);
   snprintf(tmp, sizeof(tmp), "%s.tmp", ruta);
   FILE *f = fopen(tmp, "wb");
   if (!f) {
      return;
   }
   uint8_t cab[8] = {MAGIA[0], MAGIA[1], MAGIA[2], MAGIA[3], CARATULA_ANCHO >> 8, CARATULA_ANCHO & 0xFF,
                     CARATULA_ALTO >> 8, CARATULA_ALTO & 0xFF};
   size_t bytes = (size_t)im->ancho * (size_t)im->alto * 3 / 2;
   int ok = fwrite(cab, 1, 8, f) == 8 && fwrite(im->y, 1, bytes, f) == bytes;
   ok = fclose(f) == 0 && ok;
   remove(ruta);
   if (!ok || rename(tmp, ruta) != 0) {
      remove(tmp);
   }
}

// La baja y la deja lista. 0 si funciono.
static int bajar(const char *pid, const char *uri, ImagenNV12 *im)
{
   // El servidor de imagenes de NVIDIA (img.nvidiagrid.net) las convierte y achica si se le agrega ";f=jpeg;w=..."
   // (como el cliente web y OpenNOW-Vita): JPEG de 300 de ancho, que imagen.c recorta a 2:3 y deja de 200x300.
   char url[300];
   snprintf(url, sizeof(url), "%s%s%s", strncmp(uri, "//", 2) == 0 ? "https:" : "", uri,
            strstr(uri, "img.nvidiagrid.net") ? ";f=jpeg;w=300" : "");
   const char *cab[] = {"Accept: image/jpeg,image/png;q=0.9,*/*;q=0.5", NULL};
   RedRespuesta r;
   if (red_pedir_en(RED_IMAGENES, "GET", url, NULL, NULL, cab, &r) != 0 || r.estado != 200 || !r.cuerpo) {
      if (sFallos++ < 5) {
         WHBLogPrintf("caratulas: %s: HTTP %ld %s", pid, r.estado, r.error);
      }
      red_liberar(&r);
      return -1;
   }
   char info[160];
   int ok = imagen_caratula((const uint8_t *)r.cuerpo, r.largo, im, info, sizeof(info)) == 0;
   if (!ok && sFallos++ < 5) {
      WHBLogPrintf("caratulas: %s: %s (%u bytes)", pid, info, (unsigned)r.largo);
   }
   if (ok && sBajadas++ < 3) {
      WHBLogPrintf("caratulas: %s bajada (%s, %u bytes)", pid, info, (unsigned)r.largo);
   }
   red_liberar(&r);
   return ok ? 0 : -1;
}

static int hilo(int argc, void *argv)
{
   (void)argc;
   (void)argv;
   mkdir(CARPETA_APP, 0777);
   mkdir(CARPETA, 0777);
   while (!sSalir) {
      if (sPausa) {
         OSSleepTicks(OSMillisecondsToTicks(100));
         continue;
      }
      // la pedida mas reciente (la que se esta viendo)
      char pid[24], uri[200];
      OSLockMutex(&sMutex);
      Ranura *elegida = NULL;
      for (int i = 0; i < RANURAS; i++) {
         if (sR[i].estado == PEDIDA && (!elegida || sR[i].uso > elegida->uso)) {
            elegida = &sR[i];
         }
      }
      if (elegida) {
         elegida->estado = CARGANDO;
         memcpy(pid, elegida->pid, sizeof(pid));
         memcpy(uri, elegida->uri, sizeof(uri));
      }
      OSUnlockMutex(&sMutex);
      if (!elegida) {
         OSSleepTicks(OSMillisecondsToTicks(50));
         continue;
      }

      ImagenNV12 im;
      int ok = leer_cache(pid, &im) == 0;
      if (ok) {
         sDelCache++;
      } else if (bajar(pid, uri, &im) == 0) {
         guardar_cache(pid, &im);
         ok = 1;
      }

      OSLockMutex(&sMutex);
      if (ok) {
         elegida->nv12 = im;
         elegida->estado = DECODIFICADA;
      } else {
         elegida->estado = FALLO;
         elegida->falloMs = ahora_ms();
      }
      OSUnlockMutex(&sMutex);
   }
   return 0;
}

// ---------------------------------------------------------------- hilo principal

int caratulas_iniciar(void)
{
   OSInitMutex(&sMutex);
   sHilo = memalign(16, sizeof(OSThread));
   sPila = memalign(16, PILA);
   if (!sHilo || !sPila) {
      return -1;
   }
   memset(sHilo, 0, sizeof(OSThread));
   // nucleo 2 como el hilo de red, con menos prioridad (numero mayor)
   if (!OSCreateThread(sHilo, hilo, 0, NULL, sPila + PILA, PILA, 20, OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
      return -1;
   }
   OSSetThreadName(sHilo, "UForce caratulas");
   OSResumeThread(sHilo);
   return 0;
}

static void vaciar(Ranura *r)
{
   if (r->img) {
      gpu_imagen_liberar(r->img);
      r->img = NULL;
   }
   if (r->nv12.y) {
      imagen_liberar(&r->nv12);
   }
   r->estado = VACIA;
   r->pid[0] = r->uri[0] = 0;
}

void caratulas_avisar_salida(void)
{
   sSalir = 1;
}

int caratulas_terminar(void)
{
   if (!sHilo) {
      return 0;
   }
   sSalir = 1;
   if (plat_wiiu_esperar_hilo(sHilo, 3000) != 0) {
      WHBLogPrint("caratulas: el hilo no termino en 3 s");
      return -1; // sigue usando sus ranuras: no se tocan
   }
   for (int i = 0; i < RANURAS; i++) {
      vaciar(&sR[i]);
   }
   WHBLogPrintf("caratulas: %d bajadas, %d del cache de la SD, %d fallos", sBajadas, sDelCache, sFallos);
   return 0;
}

void caratulas_cuadro(void)
{
   sCuadro++;
   sCreadas = 0;
}

void caratulas_pausar(int pausa)
{
   sPausa = pausa;
}

GpuImagen *caratula(const char *productId, const char *uri)
{
   if (!sHilo || !productId || !productId[0] || !uri || !uri[0] || strlen(productId) >= sizeof(sR[0].pid)
       || strlen(uri) >= sizeof(sR[0].uri)) {
      return NULL;
   }
   OSLockMutex(&sMutex);
   Ranura *r = NULL;
   for (int i = 0; i < RANURAS && !r; i++) {
      if (sR[i].estado != VACIA && strcmp(sR[i].pid, productId) == 0) {
         r = &sR[i];
      }
   }
   if (!r) {
      // una vacia, o la que lleve mas tiempo sin verse (nunca una que se este bajando o que ya se dibujo en este
      // cuadro: la GPU todavia la va a leer)
      for (int i = 0; i < RANURAS; i++) {
         Ranura *c = &sR[i];
         if (c->estado == VACIA) {
            r = c;
            break;
         }
         if (c->estado != CARGANDO && c->uso < sCuadro && (!r || c->uso < r->uso)) {
            r = c;
         }
      }
      if (!r) {
         OSUnlockMutex(&sMutex);
         return NULL;
      }
      vaciar(r);
      snprintf(r->pid, sizeof(r->pid), "%s", productId);
      snprintf(r->uri, sizeof(r->uri), "%s", uri);
      r->estado = PEDIDA;
   }
   r->uso = sCuadro;
   if (r->estado == FALLO && ahora_ms() - r->falloMs > REINTENTO_MS) {
      r->estado = PEDIDA;
   }
   if (r->estado == DECODIFICADA && sCreadas < CREAR_POR_CUADRO) {
      sCreadas++;
      r->img = gpu_imagen_crear(r->nv12.y, r->nv12.uv, r->nv12.ancho, r->nv12.alto);
      imagen_liberar(&r->nv12);
      if (r->img) {
         r->estado = LISTA;
      } else {
         r->estado = FALLO;
         r->falloMs = ahora_ms();
      }
   }
   GpuImagen *img = r->estado == LISTA ? r->img : NULL;
   OSUnlockMutex(&sMutex);
   return img;
}
