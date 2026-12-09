// Texto con la fuente del sistema de la Wii U (la misma del menu), dibujado con gpu.c.
// Las letras se rasterizan con FreeType al tamano exacto de cada pantalla (TV y GamePad) y se guardan en el atlas.
// Tamanos y posiciones en coordenadas virtuales (1280x720). Llamar dentro de gpu_pantalla_empezar/terminar.
#pragma once
#include <stdint.h>

int texto_iniciar(char *info, int infoLen);
void texto_terminar(void);

// Al empezar cada cuadro: si el atlas esta casi lleno, lo vacia.
void texto_cuadro(void);

// Dibuja s (UTF-8) con la parte de arriba de la linea en y. Devuelve el ancho (virtual).
float texto(float x, float y, float tam, uint32_t color, const char *s);
// Igual, centrado en cx.
float texto_centrado(float cx, float y, float tam, uint32_t color, const char *s);
// Igual, terminando en xDer.
float texto_derecha(float xDer, float y, float tam, uint32_t color, const char *s);
// 1 si la fuente tiene el caracter cp (Unicode).
int texto_tiene(uint32_t cp);
// Ancho que tendria s (virtual).
float texto_ancho(float tam, const char *s);
// Alto de una linea (virtual).
float texto_alto_linea(float tam);
// Parrafo: parte en lineas de hasta 'ancho' por los espacios. Devuelve el alto usado.
float texto_parrafo(float x, float y, float ancho, float tam, uint32_t color, const char *s);
