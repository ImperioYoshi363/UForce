// Lo propio de la Wii U para el nucleo WebRTC (rtc/plat.h esta en plat_wiiu.c).
#pragma once

// Le da a la pila de red de la consola 3 MB de memoria para bufer de recepcion (somemopt, como moonlight-wiiu),
// para que una rafaga de paquetes de video (un cuadro clave son cientos de paquetes seguidos) no se pierda en el
// socket. Llamar una vez al empezar, antes de abrir sockets (espera a que la pila de red la tome). Si falla, la
// transmision usa el bufer normal.
void plat_wiiu_memoria_red(void);
// Como quedo, para el registro ("lista (espera 0)").
const char *plat_wiiu_memoria_red_estado(void);

#include <coreinit/thread.h>
#include <stdint.h>
// Espera a que el hilo termine, hasta 'ms'. 0 = termino (y ya se le hizo OSJoinThread); -1 = sigue corriendo
// (no liberar su pila ni su OSThread).
int plat_wiiu_esperar_hilo(OSThread *hilo, uint32_t ms);
