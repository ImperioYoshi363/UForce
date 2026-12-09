// Lo que audio.c necesita de la plataforma: tocar en bucle dos anillos (izquierdo y derecho) de muestras de
// 16 bits a 48 kHz y decir por donde va. Consola: source/audio_ax.c (AX). PC: tools/pc/audio_pc.c.
#pragma once
#include <stdint.h>

// Memoria para los anillos (en la consola, alineada a una linea de cache), en ceros.
void *aplat_memoria(int bytes);
void aplat_liberar(void *p);
// Empieza a tocar los dos anillos desde el indice 0, en bucle. 0 si funciono.
int aplat_abrir(int16_t *izq, int16_t *der, int muestras);
// Indice [0, muestras) de lo que se esta tocando, o -1 si no esta tocando.
int aplat_posicion(void);
// Se escribio en el anillo (en la consola hay que sacar los datos de la cache para que los lea el DSP).
void aplat_escrito(const void *p, int bytes);
void aplat_cerrar(void);
