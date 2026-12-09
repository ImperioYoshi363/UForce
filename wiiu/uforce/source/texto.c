#include "texto.h"

#include "gpu.h"

#include <coreinit/memory.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include <whb/log.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#define TABLA       2048 // glifos guardados (potencia de 2)
#define MAX_PX      200
#define RAMPA_FILAS 4    // las primeras filas del atlas son la rampa de gpu.c

typedef struct
{
   uint32_t cp;
   uint16_t px;
   uint16_t usado;
   uint16_t x, y, w, h;
   int16_t izq, arriba;
   float avance;
} Glifo;

typedef struct
{
   int listo;
   float asc;  // pixeles de la parte de arriba de la linea a la linea base
   float alto; // alto de linea en pixeles
} Metrica;

static FT_Library sFt;
static FT_Face sCara;
static int sListo;
static int sPxActual;
static Glifo sTabla[TABLA];
static int sUsados;
static Metrica sMetricas[MAX_PX + 1];
static uint32_t sCurX, sCurY, sFilaAlto;
static int sLleno;

static uint32_t utf8_sig(const char **s)
{
   const unsigned char *p = (const unsigned char *)*s;
   uint32_t c = *p++;
   if (c >= 0xF0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
      c = ((c & 7) << 18) | ((uint32_t)(p[0] & 0x3F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
      p += 3;
   } else if (c >= 0xE0 && (p[0] & 0xC0) == 0x80 && (p[1] & 0xC0) == 0x80) {
      c = ((c & 0xF) << 12) | ((uint32_t)(p[0] & 0x3F) << 6) | (p[1] & 0x3F);
      p += 2;
   } else if (c >= 0xC0 && (p[0] & 0xC0) == 0x80) {
      c = ((c & 0x1F) << 6) | (p[0] & 0x3F);
      p += 1;
   } else if (c >= 0x80) {
      c = '?';
   }
   *s = (const char *)p;
   return c;
}

static int tamano(int px)
{
   if (px != sPxActual) {
      if (FT_Set_Pixel_Sizes(sCara, 0, (FT_UInt)px) != 0) {
         return -1;
      }
      sPxActual = px;
   }
   return 0;
}

static Metrica *metrica(int px)
{
   Metrica *m = &sMetricas[px];
   if (!m->listo && tamano(px) == 0) {
      m->asc = (float)((sCara->size->metrics.ascender + 63) >> 6);
      m->alto = (float)((sCara->size->metrics.height + 63) >> 6);
      m->listo = 1;
   }
   return m;
}

static void atlas_vaciar(void)
{
   uint32_t w, h, pitch;
   uint8_t *a = gpu_atlas(&w, &h, &pitch);
   if (a) {
      memset(a + RAMPA_FILAS * pitch, 0, (h - RAMPA_FILAS) * pitch);
      gpu_atlas_cambio();
   }
   memset(sTabla, 0, sizeof(sTabla));
   sUsados = 0;
   sCurX = 1;
   sCurY = RAMPA_FILAS + 1;
   sFilaAlto = 0;
   sLleno = 0;
}

static Glifo *glifo(uint32_t cp, int px)
{
   uint32_t h = (cp * 2654435761u) ^ ((uint32_t)px * 40503u);
   for (int i = 0; i < TABLA; i++) {
      Glifo *g = &sTabla[(h + (uint32_t)i) & (TABLA - 1)];
      if (g->usado) {
         if (g->cp == cp && g->px == px) {
            return g;
         }
         continue;
      }
      // no esta: rasterizarlo y ponerlo en el atlas
      if (sLleno || sUsados >= TABLA * 3 / 4) {
         return NULL;
      }
      if (tamano(px) != 0 || FT_Load_Char(sCara, cp, FT_LOAD_RENDER | FT_LOAD_NO_BITMAP | FT_LOAD_TARGET_LIGHT) != 0) {
         return NULL;
      }
      FT_GlyphSlot gs = sCara->glyph;
      FT_Bitmap *b = &gs->bitmap;
      uint32_t bw = b->width, bh = b->rows;
      if (b->pixel_mode != FT_PIXEL_MODE_GRAY) {
         bw = bh = 0; // no deberia pasar con FT_LOAD_NO_BITMAP; se queda como espacio
      }
      uint32_t aw, ah, pitch;
      uint8_t *a = gpu_atlas(&aw, &ah, &pitch);
      if (bw && bh) {
         if (sCurX + bw + 1 > aw) {
            sCurX = 1;
            sCurY += sFilaAlto + 1;
            sFilaAlto = 0;
         }
         if (sCurY + bh + 1 > ah) {
            sLleno = 1;
            return NULL;
         }
         for (uint32_t y = 0; y < bh; y++) {
            memcpy(a + (sCurY + y) * pitch + sCurX, b->buffer + (int)y * b->pitch, bw);
         }
         gpu_atlas_cambio();
         g->x = (uint16_t)sCurX;
         g->y = (uint16_t)sCurY;
         sCurX += bw + 1;
         if (bh > sFilaAlto) {
            sFilaAlto = bh;
         }
      }
      g->usado = 1;
      g->cp = cp;
      g->px = (uint16_t)px;
      g->w = (uint16_t)bw;
      g->h = (uint16_t)bh;
      g->izq = (int16_t)gs->bitmap_left;
      g->arriba = (int16_t)gs->bitmap_top;
      g->avance = (float)gs->advance.x / 64.0f;
      sUsados++;
      return g;
   }
   return NULL;
}

int texto_iniciar(char *info, int infoLen)
{
   void *fuente = NULL;
   uint32_t tam = 0;
   if (!OSGetSharedData(OS_SHAREDDATATYPE_FONT_STANDARD, 0, &fuente, &tam) || !fuente || !tam) {
      snprintf(info, infoLen, "texto: no se pudo leer la fuente del sistema");
      return -1;
   }
   if (FT_Init_FreeType(&sFt) != 0) {
      snprintf(info, infoLen, "texto: FreeType no inicio");
      return -1;
   }
   FT_Error e = FT_New_Memory_Face(sFt, (const FT_Byte *)fuente, (FT_Long)tam, 0, &sCara);
   if (e != 0) {
      snprintf(info, infoLen, "texto: FreeType no abrio la fuente (error %d)", (int)e);
      return -1;
   }
   atlas_vaciar();
   sListo = 1;
   snprintf(info, infoLen, "texto: fuente del sistema %s %s, %u KB, %ld glifos",
            sCara->family_name ? sCara->family_name : "?", sCara->style_name ? sCara->style_name : "",
            (unsigned)(tam / 1024), (long)sCara->num_glyphs);
   return 0;
}

void texto_terminar(void)
{
   if (sCara) {
      FT_Done_Face(sCara);
      sCara = NULL;
   }
   if (sFt) {
      FT_Done_FreeType(sFt);
      sFt = NULL;
   }
   sListo = 0;
}

void texto_cuadro(void)
{
   if (sListo && (sLleno || sUsados >= TABLA * 3 / 4)) {
      WHBLogPrintf("texto: atlas lleno (%d glifos), se vacia", sUsados);
      atlas_vaciar();
   }
}

static int px_de(float tam)
{
   int px = (int)(tam * gpu_escala() + 0.5f);
   if (px < 4) {
      px = 4;
   }
   if (px > MAX_PX) {
      px = MAX_PX;
   }
   return px;
}

static float recorrer(float x, float y, float tam, uint32_t color, const char *s, int dibuja)
{
   float esc = gpu_escala();
   if (!sListo || esc <= 0.0f || !s) {
      return 0.0f;
   }
   int px = px_de(tam);
   Metrica *m = metrica(px);
   float pluma = gpu_px_x(x);
   float inicio = pluma;
   float base = floorf(gpu_px_y(y) + 0.5f) + m->asc;
   while (*s) {
      uint32_t cp = utf8_sig(&s);
      if (cp == '\n') {
         break;
      }
      Glifo *g = glifo(cp, px);
      if (!g) {
         continue;
      }
      if (dibuja && g->w && g->h) {
         float gx = floorf(pluma + 0.5f) + (float)g->izq;
         float gy = base - (float)g->arriba;
         gpu_quad_atlas(gx, gy, gx + (float)g->w, gy + (float)g->h, (float)g->x, (float)g->y,
                        (float)(g->x + g->w), (float)(g->y + g->h), color);
      }
      pluma += g->avance;
   }
   return (pluma - inicio) / esc;
}

int texto_tiene(uint32_t cp)
{
   return sCara && FT_Get_Char_Index(sCara, cp) != 0;
}

float texto(float x, float y, float tam, uint32_t color, const char *s)
{
   return recorrer(x, y, tam, color, s, 1);
}

float texto_ancho(float tam, const char *s)
{
   return recorrer(0.0f, 0.0f, tam, 0, s, 0);
}

float texto_centrado(float cx, float y, float tam, uint32_t color, const char *s)
{
   float w = texto_ancho(tam, s);
   return texto(cx - w * 0.5f, y, tam, color, s);
}

float texto_derecha(float xDer, float y, float tam, uint32_t color, const char *s)
{
   float w = texto_ancho(tam, s);
   return texto(xDer - w, y, tam, color, s);
}

float texto_alto_linea(float tam)
{
   float esc = gpu_escala();
   if (!sListo || esc <= 0.0f) {
      return tam * 1.2f;
   }
   return metrica(px_de(tam))->alto / esc;
}

float texto_parrafo(float x, float y, float ancho, float tam, uint32_t color, const char *s)
{
   float lh = texto_alto_linea(tam);
   float yy = y;
   char linea[512];
   const char *p = s;
   while (p && *p) {
      const char *fin = NULL; // fin (exclusivo) de lo que cabe en esta linea
      const char *q = p;
      for (;;) {
         const char *w = q;
         while (*w && *w != ' ' && *w != '\n') {
            w++;
         }
         size_t len = (size_t)(w - p);
         if (len >= sizeof(linea)) {
            len = sizeof(linea) - 1;
         }
         memcpy(linea, p, len);
         linea[len] = 0;
         if (fin && texto_ancho(tam, linea) > ancho) {
            break; // esta palabra ya no cabe: cortar antes
         }
         fin = w;
         if (*w != ' ') {
            break; // fin del texto o salto de linea
         }
         q = w + 1;
      }
      size_t len = (size_t)(fin - p);
      if (len >= sizeof(linea)) {
         len = sizeof(linea) - 1;
      }
      memcpy(linea, p, len);
      linea[len] = 0;
      texto(x, yy, tam, color, linea);
      yy += lh;
      p = fin;
      while (*p == ' ') {
         p++;
      }
      if (*p == '\n') {
         p++;
      }
   }
   return yy - y;
}
