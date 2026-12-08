// Caratulas: de los bytes de una imagen (JPEG o PNG, con stb_image) a NV12 del tamano de la caratula, listo para
// gpu_imagen_crear. C puro (sin nada de la Wii U) para poder probarlo en la PC (tools/rtc_pc/prueba_imagen.c).
#pragma once
#include <stddef.h>
#include <stdint.h>

// Como la caja de un juego (2:3). Se dibujan a 140x210 en la pantalla de 1280x720 (210x315 pixeles en una TV
// de 1080p).
#define CARATULA_ANCHO 200
#define CARATULA_ALTO  300

typedef struct
{
   int ancho, alto;
   uint8_t *y;  // ancho * alto, un byte por pixel
   uint8_t *uv; // (ancho / 2) * (alto / 2) pares U,V (el mismo bloque de memoria que y)
} ImagenNV12;

// Decodifica, recorta al centro a 2:3 y escala a CARATULA_ANCHO x CARATULA_ALTO. 0 si funciono (liberar con
// imagen_liberar); si no, en 'error' queda por que.
int imagen_caratula(const uint8_t *datos, size_t largo, ImagenNV12 *out, char *error, int nerror);
// La memoria de una ImagenNV12 de ancho x alto (para leerla del cache). 0 si funciono.
int imagen_reservar(ImagenNV12 *im, int ancho, int alto);
void imagen_liberar(ImagenNV12 *im);

// RGB (3 bytes por pixel, 'paso' bytes por renglon) a NV12, con la misma conversion que el shader de gpu.c
// (BT.601 de rango completo). ancho y alto pares.
void imagen_rgb_a_nv12(const uint8_t *rgb, int paso, int ancho, int alto, ImagenNV12 *out);
