// STUN (RFC 5389) con lo que usa ICE (RFC 8445): peticiones Binding firmadas con MESSAGE-INTEGRITY (HMAC-SHA1
// con la contrasena ICE) y FINGERPRINT (CRC-32).
#pragma once
#include <stdint.h>

#define STUN_MAX 600

enum
{
   STUN_PETICION = 0x0001,
   STUN_EXITO = 0x0101,
   STUN_ERROR = 0x0111,
};

enum
{
   STUN_A_USERNAME = 0x0006,
   STUN_A_PRIORITY = 0x0024,
   STUN_A_USE_CANDIDATE = 0x0025,
   STUN_A_ICE_CONTROLLED = 0x8029,
   STUN_A_ICE_CONTROLLING = 0x802A,
};

typedef struct
{
   uint16_t tipo;
   uint8_t tid[12];
   const uint8_t *usuario;
   int largoUsuario;
   int usaCandidato;
   uint32_t prioridad;
   int tieneMapeada;
   uint32_t ipMapeada;
   uint16_t puertoMapeado;
   int rol; // 1 = ICE-CONTROLLING, 2 = ICE-CONTROLLED, 0 = ninguno
   int codigoError;
   int posIntegridad; // donde empieza MESSAGE-INTEGRITY, -1 si no viene
} StunMsg;

int stun_parece(const uint8_t *d, int n);
int stun_leer(const uint8_t *d, int n, StunMsg *m); // 0 = bien
int stun_integridad_ok(const uint8_t *d, int n, const StunMsg *m, const char *clave);

typedef struct
{
   uint8_t b[STUN_MAX];
   int n;
} StunArmado;

void stun_empezar(StunArmado *s, uint16_t tipo, const uint8_t tid[12]);
void stun_attr(StunArmado *s, uint16_t tipo, const void *v, int n);
void stun_attr32(StunArmado *s, uint16_t tipo, uint32_t v);
void stun_attr64(StunArmado *s, uint16_t tipo, uint64_t v);
void stun_attr_xor_dir(StunArmado *s, uint32_t ip, uint16_t puerto);
// Agrega MESSAGE-INTEGRITY (si clave != NULL) y FINGERPRINT (si huella).
void stun_terminar(StunArmado *s, const char *clave, int huella);

uint32_t stun_crc32(const uint8_t *d, int n);
