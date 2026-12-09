// El teclado en pantalla durante la partida: abajo en las pantallas, manda cada tecla al juego (stream_tecla) como
// un teclado de PC de Estados Unidos. Dos paginas (letras y simbolos), Mayusculas (una vez o fija), Borrar, Tab,
// Esc, Enter, flechas y otras teclas de PC. Se usa tocando las teclas o con la cruz y A; con el teclado abierto los
// botones no le llegan al juego: B borra, X es espacio, Y es Mayusculas, + es Enter y - lo cierra.
#pragma once
#include <stdint.h>

#define TJ_ARRIBA 312.0f // donde empieza el panel (coordenadas de 1280x720): lo de arriba se sigue viendo

void tj_abrir(void);
void tj_cerrar(void);
int tj_abierto(void);
// Botones del GamePad (los recien apretados, VPAD_BUTTON_...) y la cruz o la palanca (DIR_..., con repeticion).
void tj_botones(uint32_t apretados, int arriba, int abajo, int izq, int der, uint64_t ahora);
// Un toque nuevo en (x, y): 1 si cayo en el panel (y si cayo en una tecla, la pulsa).
int tj_tocar(float x, float y, uint64_t ahora);
void tj_dibujar(uint64_t ahora);
