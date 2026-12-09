// audio_plat.h en la consola: dos voces de AX (izquierda y derecha) que tocan los anillos en bucle, mezcladas a la
// tele y al GamePad. main.c ya inicio AX a 48 kHz (AXInitWithParams); si quedo a 32 kHz, las voces convierten.
#include "audio_plat.h"
#include "rtc/plat.h"

#include <coreinit/cache.h>
#include <sndcore2/core.h>
#include <sndcore2/device.h>
#include <sndcore2/voice.h>

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

static AXVoice *sVoz[2];
static int16_t *sDatos[2];
static int sMuestras;
static int sRevisado; // se comparo una vez que las dos voces vayan juntas

void *aplat_memoria(int bytes)
{
   void *p = memalign(0x40, (size_t)bytes);
   if (p) {
      memset(p, 0, (size_t)bytes);
      DCFlushRange(p, (uint32_t)bytes);
   }
   return p;
}

void aplat_liberar(void *p)
{
   free(p);
}

static void preparar(AXVoice *v, int canal, int16_t *datos, int muestras, float tasa)
{
   AXVoiceOffsets o;
   memset(&o, 0, sizeof(o));
   o.dataType = AX_VOICE_FORMAT_LPCM16;
   o.loopingEnabled = AX_VOICE_LOOP_ENABLED;
   o.loopOffset = 0;
   o.endOffset = (uint32_t)muestras - 1;
   o.currentOffset = 0;
   o.data = datos;
   AXSetVoiceOffsets(v, &o);
   AXVoiceVeData ve = {.volume = 0x8000, .delta = 0}; // 0x8000 = volumen 1.0
   AXSetVoiceVe(v, &ve);
   // la voz 0 al canal izquierdo y la 1 al derecho, en el bus principal; la tele tiene 6 canales y el GamePad 4
   AXVoiceDeviceMixData mezcla[6];
   memset(mezcla, 0, sizeof(mezcla));
   mezcla[canal].bus[0].volume = 0x8000;
   AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_TV, 0, mezcla);
   AXSetVoiceDeviceMix(v, AX_DEVICE_TYPE_DRC, 0, mezcla);
   AXSetVoiceSrcType(v, AX_VOICE_SRC_TYPE_LINEAR);
   AXSetVoiceSrcRatio(v, tasa);
}

int aplat_abrir(int16_t *izq, int16_t *der, int muestras)
{
   if (!AXIsInit()) {
      plat_log("audio: AX no esta iniciado");
      return -1;
   }
   sDatos[0] = izq;
   sDatos[1] = der;
   sMuestras = muestras;
   sRevisado = 0;
   for (int c = 0; c < 2; c++) {
      sVoz[c] = AXAcquireVoice(31, NULL, NULL);
      if (!sVoz[c]) {
         plat_log("audio: AX no dio una voz");
         aplat_cerrar();
         return -1;
      }
   }
   uint32_t salida = AXGetInputSamplesPerSec();
   float tasa = salida ? 48000.0f / (float)salida : 1.0f;
   for (int c = 0; c < 2; c++) {
      AXVoiceBegin(sVoz[c]);
      preparar(sVoz[c], c, sDatos[c], muestras, tasa);
      AXVoiceEnd(sVoz[c]);
   }
   // las dos protegidas a la vez mientras se encienden: arrancan en el mismo cuadro de AX
   AXVoiceBegin(sVoz[0]);
   AXVoiceBegin(sVoz[1]);
   AXSetVoiceState(sVoz[0], AX_VOICE_STATE_PLAYING);
   AXSetVoiceState(sVoz[1], AX_VOICE_STATE_PLAYING);
   AXVoiceEnd(sVoz[1]);
   AXVoiceEnd(sVoz[0]);
   plat_log("audio: tocando con AX a %u Hz (2 voces, anillo de %d ms)", (unsigned)salida, muestras / 48);
   return 0;
}

// Una vez, ya andando: si la voz derecha quedo corrida respecto a la izquierda (arrancaron en cuadros distintos),
// se pone a la par.
static void revisar(void)
{
   AXVoiceBegin(sVoz[0]);
   AXVoiceBegin(sVoz[1]);
   int i = (int)AXGetVoiceCurrentOffsetEx(sVoz[0], sDatos[0]);
   int d = (int)AXGetVoiceCurrentOffsetEx(sVoz[1], sDatos[1]);
   if (i != d) {
      AXVoiceOffsets o;
      memset(&o, 0, sizeof(o));
      o.dataType = AX_VOICE_FORMAT_LPCM16;
      o.loopingEnabled = AX_VOICE_LOOP_ENABLED;
      o.loopOffset = 0;
      o.endOffset = (uint32_t)sMuestras - 1;
      o.currentOffset = (uint32_t)i;
      o.data = sDatos[1];
      AXSetVoiceOffsets(sVoz[1], &o);
   }
   AXVoiceEnd(sVoz[1]);
   AXVoiceEnd(sVoz[0]);
   plat_log("audio: voces %s (izquierda %d, derecha %d)", i == d ? "a la par" : "corridas: se ajusto la derecha", i, d);
}

int aplat_posicion(void)
{
   if (!sVoz[0]) {
      return -1;
   }
   int p = (int)AXGetVoiceCurrentOffsetEx(sVoz[0], sDatos[0]);
   if (!sRevisado && p > 4800) { // ya sonaron 100 ms
      sRevisado = 1;
      revisar();
      p = (int)AXGetVoiceCurrentOffsetEx(sVoz[0], sDatos[0]);
   }
   if (p < 0 || p >= sMuestras) {
      p = ((p % sMuestras) + sMuestras) % sMuestras;
   }
   return p;
}

void aplat_escrito(const void *p, int bytes)
{
   DCFlushRange((void *)p, (uint32_t)bytes);
}

void aplat_cerrar(void)
{
   for (int c = 0; c < 2; c++) {
      if (sVoz[c]) {
         AXVoiceBegin(sVoz[c]);
         AXSetVoiceState(sVoz[c], AX_VOICE_STATE_STOPPED);
         AXVoiceEnd(sVoz[c]);
         AXFreeVoice(sVoz[c]);
         sVoz[c] = NULL;
      }
   }
}
