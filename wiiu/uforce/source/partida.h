// Una partida de GeForce NOW, de principio a fin (corre en el hilo de gfn.c, que la llama con gfn_jugar):
//  1. CloudMatch: cierra las sesiones que quedaron abiertas, crea la sesion (1280x720 a 60 fps), la sigue cada 2 s
//     en la fila, contesta los anuncios ("no se pudo mostrar", como Kasumi y OpenNOW-Vita) hasta que hay servidor;
//  2. senalizacion NVST por WebSocket (ws.c): la oferta SDP del servidor, la respuesta (stream.c / rtc/pc.c) con el
//     bloque nvstSdp, los candidatos ICE de los dos lados, latidos;
//  3. la transmision hasta que el usuario sale o se corta; al final cierra la sesion (DELETE).
// Mismo protocolo que tools/gfn_restest.py (fase 0), que funciono contra NVIDIA el 8 dic 2026.
#pragma once

// Devuelve 0 si la cerro el usuario (volver a la lista) o 1 si ya quedo GFN_FIN_JUEGO con el motivo.
int partida_jugar(const char *appId, const char *nombre);

// Tamano, cuadros por segundo y tope de kbps que se piden (ajustes.txt puede cambiar el tope y transport-cc).
#define PARTIDA_ANCHO 1280
#define PARTIDA_ALTO  720
#define PARTIDA_FPS   60
#define PARTIDA_KBPS  10000 // lo que GreenU usa con xCloud en el Wi-Fi de la consola
