// SCTP minimo sobre DTLS (RFC 4960 + RFC 8831) para los canales de datos de WebRTC: asociacion (INIT/COOKIE,
// tambien si los dos lados mandan INIT a la vez), DATA con reordenado y reensamblado, SACK con bloques de huecos,
// reenvio por tiempo y por 3 avisos de falta, HEARTBEAT. Todos los canales son confiables y ordenados (los de
// xCloud lo son), asi que no se anuncian FORWARD-TSN ni RE-CONFIG.
#pragma once
#include <stdint.h>

typedef struct Sctp Sctp;

typedef struct
{
   void (*salida)(void *ud, const uint8_t *d, int n); // paquete SCTP para mandar por DTLS
   void (*mensaje)(void *ud, uint16_t sid, uint32_t ppid, const uint8_t *d, int n);
   void (*abierta)(void *ud); // asociacion establecida
   void *ud;
} SctpEventos;

Sctp *sctp_crear(const SctpEventos *ev, uint16_t puerto);
void sctp_conectar(Sctp *s);                          // manda INIT
void sctp_recibir(Sctp *s, const uint8_t *d, int n); // un paquete que llego por DTLS
void sctp_tiempo(Sctp *s);                            // reenvios
int sctp_enviar(Sctp *s, uint16_t sid, uint32_t ppid, const uint8_t *d, int n);
int sctp_estado(const Sctp *s); // 0 cerrada, 1 INIT mandado, 2 COOKIE mandada, 3 establecida, 4 terminada
int sctp_pendientes(const Sctp *s);
void sctp_destruir(Sctp *s);

uint32_t sctp_crc32c(const uint8_t *d, int n);
