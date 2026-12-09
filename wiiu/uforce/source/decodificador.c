#include "decodificador.h"

#include <coreinit/cache.h>
#include <coreinit/time.h>
#include <h264/decode.h>

#include <malloc.h>
#include <stdio.h>
#include <string.h>

// Hasta 1920x1088 (pitch alineado a 256), NV12 = 1.5 bytes por pixel.
#define MAX_PITCH      2048
#define MAX_HEIGHT     1088
#define FRAME_BYTES    (MAX_PITCH * MAX_HEIGHT * 3 / 2)
#define NUM_FRAMES     4
#define BITSTREAM_MAX  (4 * 1024 * 1024)

static void *sMem;
static uint32_t sMemSize;
static uint8_t *sFrames[NUM_FRAMES];
static int sNextFrame;
static uint8_t *sBits;

static FrameNV12 sOut;
static int sHaveOut;
static volatile uint32_t sOutCount;

// Lo llama la biblioteca dentro de H264DECExecute cuando sale un cuadro.
static void on_output(H264DecodeOutput *out)
{
   if (!out || out->frameCount <= 0 || !out->decodeResults) {
      return;
   }
   H264DecodeResult *r = out->decodeResults[out->frameCount - 1];
   if (!r || !r->framebuffer) {
      return;
   }
   sOut.width = r->width;
   sOut.height = r->height;
   sOut.pitch = r->nextLine;
   sOut.status = r->status;
   if (r->cropEnableFlag) {
      sOut.cropLeft = r->cropLeft;
      sOut.cropRight = r->cropRight;
      sOut.cropTop = r->cropTop;
      sOut.cropBottom = r->cropBottom;
   } else {
      sOut.cropLeft = sOut.cropRight = sOut.cropTop = sOut.cropBottom = 0;
   }
   sOut.matrix = 2;
   if (r->vui_parameters_present_flag && r->vui_parameters
       && r->vui_parameters->colour_description_present_flag) {
      sOut.matrix = r->vui_parameters->matrix_coefficients;
   }
   sOut.y = (const uint8_t *)r->framebuffer;
   // Igual que moonlight-wiiu: el plano UV va justo despues del plano Y, con el alto redondeado a 16.
   sOut.uv = sOut.y + (uint32_t)sOut.pitch * (((uint32_t)sOut.height + 15) & ~15u);
   sHaveOut = 1;
   sOutCount++;
}

static void liberar(void)
{
   free(sMem);
   sMem = NULL;
   for (int i = 0; i < NUM_FRAMES; i++) {
      free(sFrames[i]);
      sFrames[i] = NULL;
   }
   free(sBits);
   sBits = NULL;
   sHaveOut = 0;
}

// Prepara la biblioteca sobre sMem (ya reservada) y la deja lista para decodificar. *abierto = 1 si H264DECOpen
// funciono (para cerrarlo si lo que sigue falla).
static H264Error iniciar(int *abierto)
{
   H264Error e = H264DECInitParam(sMemSize, sMem);
   if (e == H264_ERROR_OK) {
      e = H264DECSetParam_FPTR_OUTPUT(sMem, on_output);
   }
   if (e == H264_ERROR_OK) {
      e = H264DECSetParam_OUTPUT_PER_FRAME(sMem, 1);
   }
   if (e == H264_ERROR_OK) {
      e = H264DECOpen(sMem);
      *abierto = e == H264_ERROR_OK;
   }
   if (e == H264_ERROR_OK) {
      e = H264DECBegin(sMem);
   }
   return e;
}

int dec_open(char *info, int infoLen)
{
   if (sMem) {
      snprintf(info, infoLen, "decodificador: ya estaba abierto");
      return 0;
   }
   sHaveOut = 0;
   sNextFrame = 0;
   sOutCount = 0;
   uint32_t need = 0;
   H264Error e = H264DECMemoryRequirement(100, 42, 1920, 1088, &need);
   if (e != H264_ERROR_OK || need == 0) {
      snprintf(info, infoLen, "MemoryRequirement err=0x%X", (unsigned)e);
      return -1;
   }
   sMemSize = need;
   sMem = memalign(0x400, sMemSize);
   sBits = memalign(0x400, BITSTREAM_MAX);
   for (int i = 0; i < NUM_FRAMES; i++) {
      sFrames[i] = memalign(0x1000, FRAME_BYTES);
   }
   int memoria = sMem && sBits;
   for (int i = 0; i < NUM_FRAMES; i++) {
      memoria = memoria && sFrames[i];
   }
   if (!memoria) {
      snprintf(info, infoLen, "sin memoria (%u KB)", (unsigned)(sMemSize / 1024));
      liberar();
      return -1;
   }

   H264Error seg = H264DECCheckMemSegmentation(sMem, sMemSize);
   H264Error segFrames = H264_ERROR_OK;
   for (int i = 0; i < NUM_FRAMES; i++) {
      H264Error s = H264DECCheckMemSegmentation(sFrames[i], FRAME_BYTES);
      if (s != H264_ERROR_OK) {
         segFrames = s;
      }
   }

   int abierto = 0;
   e = iniciar(&abierto);
   snprintf(info, infoLen, "decodificador: %u KB, seg=0x%X/0x%X, abrir=0x%X", (unsigned)(sMemSize / 1024),
            (unsigned)seg, (unsigned)segFrames, (unsigned)e);
   if (e != H264_ERROR_OK) {
      if (abierto) {
         H264DECClose(sMem);
      }
      liberar();
      return -1;
   }
   return 0;
}

int dec_reiniciar(char *info, int infoLen)
{
   if (!sMem) {
      snprintf(info, infoLen, "el decodificador no estaba abierto");
      return -1;
   }
   H264DECFlush(sMem);
   H264DECEnd(sMem);
   H264DECClose(sMem);
   int abierto = 0;
   H264Error e = iniciar(&abierto);
   snprintf(info, infoLen, "decodificador reiniciado (0x%X)", (unsigned)e);
   if (e != H264_ERROR_OK) {
      if (abierto) {
         H264DECClose(sMem);
      }
      liberar();
      return -1;
   }
   return 0;
}

int32_t dec_decode(const uint8_t *au, uint32_t len, double timestamp, uint64_t *ticks)
{
   if (len > BITSTREAM_MAX) {
      len = BITSTREAM_MAX; // no deberia pasar: el mayor cuadro de xCloud medido es de cientos de KB
   }
   memcpy(sBits, au, len);
   DCFlushRange(sBits, len);

   uint8_t *target = sFrames[sNextFrame];
   sNextFrame = (sNextFrame + 1) % NUM_FRAMES;

   OSTime t0 = OSGetTime();
   H264Error e = H264DECSetBitstream(sMem, sBits, len, timestamp);
   if (e == H264_ERROR_OK) {
      e = H264DECExecute(sMem, target);
   }
   *ticks = (uint64_t)(OSGetTime() - t0);
   return (int32_t)e;
}

const FrameNV12 *dec_frame(void)
{
   if (!sHaveOut) {
      return NULL;
   }
   // El hardware escribio el cuadro en memoria: que la CPU no lea datos viejos de su cache.
   uint32_t bytes = (uint32_t)sOut.pitch * (((uint32_t)sOut.height + 15) & ~15u) * 3 / 2;
   if (bytes > FRAME_BYTES) {
      bytes = FRAME_BYTES;
   }
   DCInvalidateRange((void *)sOut.y, bytes);
   return &sOut;
}

uint32_t dec_output_count(void)
{
   return sOutCount;
}

int dec_abierto(void)
{
   return sMem != NULL;
}

void dec_close(void)
{
   if (sMem) {
      H264DECFlush(sMem);
      H264DECEnd(sMem);
      H264DECClose(sMem);
   }
   liberar();
}
