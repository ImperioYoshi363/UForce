// DTLS 1.2 (mbedTLS) como cliente, para WebRTC: certificado propio autofirmado (ECDSA P-256), extension
// use_srtp y exportacion de las claves SRTP (RFC 5764). El servidor se valida comparando la huella SHA-256 de su
// certificado con la que vino en la respuesta SDP.
#pragma once
#include <stddef.h>
#include <stdint.h>

// Una vez al empezar: generador aleatorio y certificado propio. 0 = bien.
int rtc_iniciar(void);
void rtc_azar(void *buf, size_t n);
const char *rtc_huella(void); // "AB:CD:..." (SHA-256 del certificado propio)

typedef struct Dtls Dtls;
typedef int (*DtlsEnviar)(void *ud, const uint8_t *d, int n);
typedef void (*DtlsDatos)(void *ud, const uint8_t *d, int n);

Dtls *dtls_crear(DtlsEnviar enviar, DtlsDatos datos, void *ud);
int dtls_empezar(Dtls *d, const char *huellaRemota); // manda el ClientHello
int dtls_recibir(Dtls *d, const uint8_t *dat, int n); // un datagrama DTLS; <0 = error fatal
int dtls_tiempo(Dtls *d);                              // reenvios del handshake; <0 = error fatal
int dtls_conectado(const Dtls *d);
int dtls_escribir(Dtls *d, const uint8_t *dat, int n);
// Claves SRTP despues de conectar. perfil: 1 = AES128_CM_HMAC_SHA1_80, 2 = AES128_CM_HMAC_SHA1_32.
int dtls_claves_srtp(const Dtls *d, uint8_t clienteClave[16], uint8_t clienteSal[14], uint8_t servidorClave[16],
                     uint8_t servidorSal[14], int *perfil);
const char *dtls_suite(const Dtls *d);
void dtls_destruir(Dtls *d);
