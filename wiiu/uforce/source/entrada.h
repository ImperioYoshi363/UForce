// Los controles en GeForce NOW: lo que va y viene por el canal de datos input_channel_v1. Solo armar y leer bytes
// (sin hilos ni red), para que se pueda probar en la PC. El formato es el que siguen Kasumi y OpenNOW-vita (el
// control, el teclado y el raton) y CloudNow (la vibracion):
//
//   servidor -> saludo: 0e 02 VV VV (526 y la version del protocolo, en little endian; la consola recibe 3)
//   cliente  -> latido: 02 00 00 00, cada 2 s
//   cliente  -> estado del control, como un mando de Xbox (XInput): 38 bytes (version 2) o esos 38 con una
//               envoltura de 12 delante (version 3: 0x23, la hora en us en big endian, 0x21 y el largo)
//   cliente  -> raton: mover (relativo: no hay posicion absoluta) y botones; teclas (codigo virtual de Windows y
//               scancode). En la version 3 los botones y las teclas van con otra envoltura (0x23, la hora, 0x22,
//               sin largo)
//   cliente  -> "el control vibra": tipo 13 y un 1 (0d 00 00 00 00 01; en la version 3 con la envoltura 0x22).
//               Segun CloudNow, sin eso el servidor no manda ninguna vibracion
//   servidor -> vibracion: los dos motores del mando de Xbox, de 0 a 65535, sin duracion (dura hasta la siguiente)
#pragma once
#include <stdint.h>

// botones de XInput
#define EN_ARRIBA    0x0001
#define EN_ABAJO     0x0002
#define EN_IZQUIERDA 0x0004
#define EN_DERECHA   0x0008
#define EN_MENU      0x0010 // START
#define EN_VISTA     0x0020 // BACK
#define EN_LS        0x0040 // presionar la palanca izquierda
#define EN_RS        0x0080
#define EN_LB        0x0100
#define EN_RB        0x0200
#define EN_GUIA      0x0400
#define EN_A         0x1000
#define EN_B         0x2000
#define EN_X         0x4000
#define EN_Y         0x8000

typedef struct
{
   uint16_t botones;       // EN_...
   uint8_t lt, rt;         // gatillos, 0..255
   int16_t lx, ly, rx, ry; // palancas, -32767..32767, arriba = positivo
} EnMando;

#define EN_MAX 50 // bytes del mensaje mas largo (el estado del control, version 3)

// botones del raton
#define EN_RATON_IZQ 1
#define EN_RATON_MEDIO 2
#define EN_RATON_DER 3
#define EN_RATON_MAX_PASO 4096 // lo mas que se mueve en un mensaje (mas que eso el servidor lo toma por un error)

#define EN_MOD_SHIFT 0x01 // en los modificadores de una tecla

// El saludo del servidor: la version del protocolo (2 o mas), o 0 si el mensaje no es un saludo.
int en_saludo(const uint8_t *d, int n);
// El latido (4 bytes).
int en_latido(uint8_t out[4]);
// El aviso de que el control vibra (1) o ya no (0): 6 bytes, o 16 en la version 3.
int en_haptica(int activa, uint64_t us, int version, uint8_t out[EN_MAX]);
// La hora es en microsegundos desde que empezo la conexion. Todas devuelven los bytes armados.
int en_mando(const EnMando *m, uint64_t us, int version, uint8_t out[EN_MAX]);                   // 38 o 50
int en_raton_mover(int dx, int dy, uint64_t us, int version, uint8_t out[EN_MAX]);              // 22 o 34
int en_raton_boton(int boton, int abajo, uint64_t us, int version, uint8_t out[EN_MAX]);        // 18 o 28
int en_tecla(uint16_t vk, uint16_t scan, uint16_t mods, int abajo, uint64_t us, int version,
             uint8_t out[EN_MAX]);                                                               // 18 o 28
// La tecla de un caracter en un teclado de Estados Unidos (el de los servidores): 1 si hay.
int en_tecla_de(char c, uint16_t *vk, uint16_t *scan, uint16_t *mods);
// Una orden de vibracion: 1 si lo era (con el mando al que va y los motores grande y chico), 0 si no.
int en_vibracion(const uint8_t *d, int n, int *mando, uint16_t *fuerte, uint16_t *debil);
