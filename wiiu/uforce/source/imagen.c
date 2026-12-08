#include "imagen.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// stb_image (dominio publico / MIT, https://github.com/nothings/stb), solo JPEG y PNG, desde memoria.
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_LINEAR
#define STBI_NO_HDR
#define STBI_MAX_DIMENSIONS 8192 // una imagen rara no se come la memoria
#define STBI_NO_THREAD_LOCALS    // elf2rpl no acepta variables por hilo (TLS); solo el hilo de caratulas lo usa
#define STB_IMAGE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "stb_image.h"
#pragma GCC diagnostic pop

int imagen_reservar(ImagenNV12 *im, int ancho, int alto)
{
   memset(im, 0, sizeof(*im));
   uint8_t *m = malloc((size_t)ancho * (size_t)alto * 3 / 2);
   if (!m) {
      return -1;
   }
   im->ancho = ancho;
   im->alto = alto;
   im->y = m;
   im->uv = m + (size_t)ancho * (size_t)alto;
   return 0;
}

void imagen_liberar(ImagenNV12 *im)
{
   free(im->y);
   memset(im, 0, sizeof(*im));
}

static uint8_t sat(int v)
{
   return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// El shader hace R = Y + 1.13983 V', G = Y - 0.39465 U' - 0.58060 V', B = Y + 2.03211 U' (U' = U - 0.5,
// V' = V - 0.5, todo de 0 a 1): esto es lo inverso, en enteros (x 1024).
void imagen_rgb_a_nv12(const uint8_t *rgb, int paso, int ancho, int alto, ImagenNV12 *out)
{
   for (int y = 0; y < alto; y++) {
      const uint8_t *p = rgb + (size_t)y * (size_t)paso;
      uint8_t *o = out->y + (size_t)y * (size_t)ancho;
      for (int x = 0; x < ancho; x++, p += 3) {
         o[x] = sat((306 * p[0] + 601 * p[1] + 117 * p[2] + 512) >> 10);
      }
   }
   for (int y = 0; y < alto / 2; y++) {
      const uint8_t *a = rgb + (size_t)(2 * y) * (size_t)paso;
      const uint8_t *b = a + paso;
      uint8_t *o = out->uv + (size_t)y * (size_t)ancho;
      for (int x = 0; x < ancho / 2; x++) {
         // promedio de los cuatro pixeles del bloque
         int r = a[6 * x] + a[6 * x + 3] + b[6 * x] + b[6 * x + 3];
         int g = a[6 * x + 1] + a[6 * x + 4] + b[6 * x + 1] + b[6 * x + 4];
         int bl = a[6 * x + 2] + a[6 * x + 5] + b[6 * x + 2] + b[6 * x + 5];
         int lum = 306 * r + 601 * g + 117 * bl; // Y x 4 x 1024
         // U = 0.49210 (B - Y) + 128, V = 0.87732 (R - Y) + 128 (lo que se sale, como el rojo puro, se recorta)
         int u = (int)(((long long)504 * (bl * 1024 - lum)) >> 22);
         int v = (int)(((long long)898 * (r * 1024 - lum)) >> 22);
         o[2 * x] = sat(u + 128);
         o[2 * x + 1] = sat(v + 128);
      }
   }
}

// Promedio de la caja de la imagen original que le toca a cada pixel de la salida (o el pixel mas cercano si se
// agranda).
static void escalar(const uint8_t *src, int sw, int cx, int cy, int cw, int ch, uint8_t *dst, int dw, int dh)
{
   for (int oy = 0; oy < dh; oy++) {
      int y0 = cy + (int)((long long)oy * ch / dh), y1 = cy + (int)((long long)(oy + 1) * ch / dh);
      y1 = y1 > y0 ? y1 : y0 + 1;
      for (int ox = 0; ox < dw; ox++) {
         int x0 = cx + (int)((long long)ox * cw / dw), x1 = cx + (int)((long long)(ox + 1) * cw / dw);
         x1 = x1 > x0 ? x1 : x0 + 1;
         unsigned r = 0, g = 0, b = 0, n = 0;
         for (int y = y0; y < y1; y++) {
            const uint8_t *p = src + ((size_t)y * (size_t)sw + (size_t)x0) * 3;
            for (int x = x0; x < x1; x++, p += 3) {
               r += p[0];
               g += p[1];
               b += p[2];
               n++;
            }
         }
         uint8_t *o = dst + ((size_t)oy * (size_t)dw + (size_t)ox) * 3;
         o[0] = (uint8_t)(r / n);
         o[1] = (uint8_t)(g / n);
         o[2] = (uint8_t)(b / n);
      }
   }
}

int imagen_caratula(const uint8_t *datos, size_t largo, ImagenNV12 *out, char *error, int nerror)
{
   memset(out, 0, sizeof(*out));
   if (!datos || largo < 8 || largo > 0x7FFFFFFF) {
      snprintf(error, (size_t)nerror, "imagen vacia");
      return -1;
   }
   int w = 0, h = 0, n = 0;
   uint8_t *rgb = stbi_load_from_memory(datos, (int)largo, &w, &h, &n, 3);
   if (!rgb) {
      snprintf(error, (size_t)nerror, "no se pudo leer la imagen (%s; empieza con %02X %02X %02X %02X)",
               stbi_failure_reason(), datos[0], datos[1], datos[2], datos[3]);
      return -1;
   }
   // recorte al centro a 2:3
   int cx = 0, cy = 0, cw = w, ch = h;
   if ((long long)w * CARATULA_ALTO > (long long)h * CARATULA_ANCHO) {
      cw = (int)((long long)h * CARATULA_ANCHO / CARATULA_ALTO); // muy ancha (por ejemplo cuadrada)
      cx = (w - cw) / 2;
   } else {
      ch = (int)((long long)w * CARATULA_ALTO / CARATULA_ANCHO); // muy alta
      cy = (h - ch) / 2;
   }
   uint8_t *chica = malloc((size_t)CARATULA_ANCHO * CARATULA_ALTO * 3);
   if (!chica || cw <= 0 || ch <= 0 || imagen_reservar(out, CARATULA_ANCHO, CARATULA_ALTO) != 0) {
      free(chica);
      stbi_image_free(rgb);
      snprintf(error, (size_t)nerror, "sin memoria");
      return -1;
   }
   escalar(rgb, w, cx, cy, cw, ch, chica, CARATULA_ANCHO, CARATULA_ALTO);
   stbi_image_free(rgb);
   imagen_rgb_a_nv12(chica, CARATULA_ANCHO * 3, CARATULA_ANCHO, CARATULA_ALTO, out);
   free(chica);
   snprintf(error, (size_t)nerror, "%dx%d", w, h); // de que tamano vino (para el registro)
   return 0;
}
