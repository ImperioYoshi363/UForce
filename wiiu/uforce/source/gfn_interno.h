// Lo que partida.c (la partida, que corre en el hilo de gfn.c) usa de gfn.c. No es para nadie mas.
#pragma once
#include "gfn.h"

#include <stdint.h>

// Como se presenta UForce ante CloudMatch: el cliente web (play.geforcenow.com), como tools/gfn_restest.py.
#define GFN_PLAY        "https://play.geforcenow.com"
#define GFN_WEB_VERSION "2.0.89.154"

const char *gfn_i_jwt(void);         // el token para "Authorization: GFNJWT ..."
const char *gfn_i_dispositivo(void); // x-device-id
const char *gfn_i_cloudmatch(void);  // https://prod.cloudmatchbeta.nvidiagrid.net (o el falso de la prueba en la PC)
int gfn_i_renovar(void);             // renueva el token sin tocar la pantalla; 0 = bien
int gfn_i_dejar(void);               // 1 si hay que dejar de jugar (lo pidio el usuario o se sale de la app)
int gfn_i_esperar(uint32_t ms);      // espera en pedazos de 50 ms; 1 si hay que dejar de jugar
void gfn_i_paso(const char *paso);   // sigue en GFN_PREPARANDO con este paso (se traduce con T)
void gfn_i_fila(int lugar);          // lugar en la fila (0 = no hay fila)
void gfn_i_lugar(const char *lugar); // donde quedo el servidor
void gfn_i_jugando(void);            // GFN_JUGANDO
void gfn_i_sesion(int limiteS);      // ya hay servidor: desde ahora corre la sesion (limiteS: 0 = no se sabe)
// GFN_FIN_JUEGO: que paso y el detalle (los dos se traducen con T si estan en la tabla).
void gfn_i_fin(const char *error, const char *detalle);
