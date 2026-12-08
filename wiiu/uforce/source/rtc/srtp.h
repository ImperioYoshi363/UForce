// SRTP / SRTCP (RFC 3711) con AES-128 en modo contador y HMAC-SHA1, los dos perfiles de DTLS-SRTP que piden los
// navegadores: AES128_CM_HMAC_SHA1_80 y AES128_CM_HMAC_SHA1_32 (en SRTCP la firma es de 80 bits en los dos).
#pragma once
#include <stdint.h>

#include <mbedtls/aes.h>
#include <mbedtls/md.h>

#define SRTP_FLUJOS 8

typedef struct
{
   mbedtls_aes_context aesRtp, aesRtcp;
   mbedtls_md_context_t macRtp, macRtcp;
   uint8_t salRtp[14], salRtcp[14];
   int etiquetaRtp; // bytes de firma en RTP: 10 u 4
   struct
   {
      uint32_t ssrc, roc;
      uint16_t sl;
      uint8_t usado;
   } flujo[SRTP_FLUJOS];
   int siguienteFlujo;
   uint32_t indiceRtcp; // de lo que mandamos
} Srtp;

// perfil: 1 = _80, 2 = _32 (como dtls_claves_srtp)
void srtp_iniciar(Srtp *s, const uint8_t clave[16], const uint8_t sal[14], int perfil);
int srtp_abrir_rtp(Srtp *s, uint8_t *p, int n);  // verifica y descifra en su lugar: largo nuevo o -1
int srtp_abrir_rtcp(Srtp *s, uint8_t *p, int n); // igual para SRTCP
int srtp_cerrar_rtcp(Srtp *s, uint8_t *p, int n); // cifra y firma; el bufer necesita 14 bytes libres al final
void srtp_liberar(Srtp *s);

// Derivacion de claves de RFC 3711 4.3 (para la prueba con los vectores del apendice B.3).
void srtp_derivar(const uint8_t clave[16], const uint8_t sal[14], uint8_t etiqueta, uint8_t *out, int n);
