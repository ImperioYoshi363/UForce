// Bufer de video: junta los paquetes RTP H.264 de cada cuadro (por marca de tiempo), los ordena, desempaca FU-A y
// STAP-A a Annex B y entrega unidades de acceso completas. Pide reenvio (NACK) de cada hueco (y lo repite hasta 3
// veces si no llega), espera hasta 200 ms a un cuadro incompleto y, si se pierde uno, no entrega nada hasta el
// siguiente IDR (para no ensuciar la imagen). Un cuadro solo sale si empieza justo despues del anterior (asi se nota
// cuando se pierde un cuadro entero de un solo paquete).
// Basado en la logica de video_jitter.cpp de green-nx.
#pragma once
#include <stdint.h>

typedef struct Jitter Jitter;

typedef struct
{
   void (*cuadro)(void *ud, const uint8_t *au, int n, int clave, uint32_t ts);
   void (*nack)(void *ud, uint16_t pid, uint16_t blp);
   void *ud;
} JitterEventos;

typedef struct
{
   uint32_t paquetes, cuadros, tirados, nacks, reintentos, recuperados, resincronias, sinLugar, relleno;
   uint32_t ultimoTam;
} JitterEstad;

Jitter *jitter_crear(const JitterEventos *ev);
void jitter_rtp(Jitter *j, const uint8_t *rtp, int n, uint64_t ahora); // paquete RTP ya descifrado
void jitter_tiempo(Jitter *j, uint64_t ahora); // reintenta los NACK y entrega o tira cuadros vencidos
uint32_t jitter_rtt(const Jitter *j);           // ida y vuelta estimada con los reenvios (ms)
int jitter_quiere_clave(Jitter *j); // devuelve y borra la bandera
int jitter_esperando_clave(const Jitter *j);
int jitter_reporte(Jitter *j, uint8_t *fraccion, uint32_t *perdidos, uint32_t *maxExt);
void jitter_reiniciar(Jitter *j);
void jitter_estad(const Jitter *j, JitterEstad *e);
void jitter_destruir(Jitter *j);
