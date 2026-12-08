// Lo que el nucleo WebRTC (carpeta rtc/) necesita de la plataforma: reloj, registro y sockets UDP.
// Hay una version para la Wii U (source/plat_wiiu.c) y otra para la PC (tools/rtc_pc/plat_pc.c), para poder
// probar todo en la PC contra un par WebRTC local antes de llevarlo a la consola.
#pragma once
#include <stdint.h>

// Milisegundos desde algun momento fijo (solo sirve para medir intervalos).
uint64_t plat_ms(void);
// Lo mismo en microsegundos (para medir lo que tarda algo).
uint64_t plat_us(void);

// Una linea al registro (sin '\n' al final).
void plat_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

// Direccion IPv4 y puerto en el orden del host (192.168.1.20 = 0xC0A80114).
typedef struct
{
   uint32_t ip;
   uint16_t puerto;
} PlatDir;

int plat_udp_abrir(void); // socket UDP en 0.0.0.0 con un puerto libre; -1 si falla
int plat_udp_puerto(int s);
int plat_udp_enviar(int s, const PlatDir *a, const void *d, int n);                // bytes enviados o -1
int plat_udp_recibir(int s, PlatDir *de, void *d, int max, int esperaMs);          // >0 bytes, 0 nada, <0 error
int plat_udp_esperar(int s, int esperaMs);                                          // 1 si hay datos, 0 si no
void plat_udp_cerrar(int s);
// Abre otro socket con la siguiente configuracion que tenga la plataforma (en la consola: otro bufer de recepcion)
// y cierra s; -1 (y s queda como estaba) si no hay mas. pc.c lo usa cuando el servidor STUN no contesta.
int plat_udp_otro_modo(int s);
// Escribe en el registro los contadores de envios y recepciones (para diagnosticar cuando no llega nada).
void plat_udp_diag(const char *cuando);
int plat_ip_local(uint32_t *ip);                // la IPv4 de la red local de este aparato
int plat_resolver(const char *host, uint32_t *ip); // DNS (IPv4)
