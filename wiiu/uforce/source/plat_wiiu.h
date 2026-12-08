// Lo propio de la Wii U que usan varios modulos. Fase 1: solo esperar hilos (la parte de red de GreenU llega con la
// fase 2, la transmision).
#pragma once

#include <coreinit/thread.h>
#include <stdint.h>

// Espera a que el hilo termine, hasta 'ms'. 0 = termino (y ya se le hizo OSJoinThread); -1 = sigue corriendo
// (no liberar su pila ni su OSThread).
int plat_wiiu_esperar_hilo(OSThread *hilo, uint32_t ms);
