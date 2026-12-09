// audio_plat.h en la PC (para prueba_partida.exe): imita las voces de AX. Un "DSP" avanza por el anillo a 48 kHz
// segun el reloj (con una deriva opcional, para probar el servo de audio.c) y graba en un WAV lo que va tocando,
// justo antes de que audio.c lo ponga en ceros: el WAV es lo que se oiria en la consola.
#include "audio_plat.h"
#include "plat.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

const char *audio_pc_wav;  // ruta del WAV (la pone prueba_partida.c); NULL = no grabar
double audio_pc_deriva;    // ppm: positivo = el "DSP" va mas rapido que 48 kHz

static int16_t *sIzq, *sDer;
static int sMuestras;
static uint64_t sT0, sTocadas;
static FILE *sWav;
static uint32_t sBytesWav;
static int sTocando;

void *aplat_memoria(int bytes)
{
   return calloc(1, (size_t)bytes);
}

void aplat_liberar(void *p)
{
   free(p);
}

static void wav_cabecera(FILE *f, uint32_t datos)
{
   uint8_t h[44];
   memcpy(h, "RIFF", 4);
   uint32_t v = 36 + datos;
   memcpy(h + 4, &v, 4);
   memcpy(h + 8, "WAVEfmt ", 8);
   v = 16;
   memcpy(h + 16, &v, 4);
   uint16_t s = 1; // PCM
   memcpy(h + 20, &s, 2);
   s = 2; // canales
   memcpy(h + 22, &s, 2);
   v = 48000;
   memcpy(h + 24, &v, 4);
   v = 48000 * 4;
   memcpy(h + 28, &v, 4);
   s = 4;
   memcpy(h + 32, &s, 2);
   s = 16;
   memcpy(h + 34, &s, 2);
   memcpy(h + 36, "data", 4);
   memcpy(h + 40, &datos, 4);
   fseek(f, 0, SEEK_SET);
   fwrite(h, 1, sizeof(h), f);
   fseek(f, 0, SEEK_END);
}

int aplat_abrir(int16_t *izq, int16_t *der, int muestras)
{
   sIzq = izq;
   sDer = der;
   sMuestras = muestras;
   sT0 = plat_us();
   sTocadas = 0;
   sBytesWav = 0;
   sWav = audio_pc_wav ? fopen(audio_pc_wav, "wb") : NULL;
   if (sWav) {
      wav_cabecera(sWav, 0);
   }
   sTocando = 1;
   plat_log("audio: tocando (DSP imitado, deriva %+.0f ppm)%s%s", audio_pc_deriva, sWav ? ", grabando " : "",
            sWav ? audio_pc_wav : "");
   return 0;
}

int aplat_posicion(void)
{
   if (!sTocando) {
      return -1;
   }
   uint64_t deberian = (uint64_t)((double)(plat_us() - sT0) * 0.048 * (1.0 + audio_pc_deriva / 1e6));
   while (sTocadas < deberian) {
      int k = (int)(sTocadas % (uint64_t)sMuestras);
      if (sWav) {
         int16_t par[2] = {sIzq[k], sDer[k]};
         fwrite(par, sizeof(par), 1, sWav);
         sBytesWav += 4;
      }
      sTocadas++;
   }
   return (int)(sTocadas % (uint64_t)sMuestras);
}

void aplat_escrito(const void *p, int bytes)
{
   (void)p;
   (void)bytes;
}

void aplat_cerrar(void)
{
   if (sWav) {
      wav_cabecera(sWav, sBytesWav);
      fclose(sWav);
      sWav = NULL;
   }
   sTocando = 0;
}
