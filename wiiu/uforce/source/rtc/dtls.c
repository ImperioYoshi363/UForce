#include "dtls.h"

#include "plat.h"

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/ecp.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static mbedtls_entropy_context sEntropia;
static mbedtls_ctr_drbg_context sAzar;
static mbedtls_pk_context sClave;
static mbedtls_x509_crt sCert;
static char sHuella[100];
static int sListo;

struct Dtls
{
   mbedtls_ssl_context ssl;
   mbedtls_ssl_config conf;
   DtlsEnviar enviar;
   DtlsDatos datos;
   void *ud;
   const uint8_t *pendiente;
   int largoPendiente;
   uint64_t tInicio;
   uint32_t tInter, tFinal;
   int estado; // 0 sin empezar, 1 handshake, 2 conectado, -1 error
   char huellaRemota[100];
   uint8_t maestro[48], aleatorio[64];
   mbedtls_tls_prf_types tipoPrf;
   int tieneMaestro;
   uint8_t material[60];
   int perfil;
   uint8_t lectura[16384];
};

static void error_texto(const char *que, int r)
{
   char t[128];
   mbedtls_strerror(r, t, sizeof(t));
   plat_log("dtls: %s: -0x%04x %s", que, (unsigned)-r, t);
}

void rtc_azar(void *buf, size_t n)
{
   mbedtls_ctr_drbg_random(&sAzar, buf, n);
}

const char *rtc_huella(void)
{
   return sHuella;
}

static void huella_de(const uint8_t *der, size_t n, char *out)
{
   uint8_t h[32];
   mbedtls_sha256_ret(der, n, h, 0);
   for (int i = 0; i < 32; i++) {
      sprintf(out + i * 3, i < 31 ? "%02X:" : "%02X", h[i]);
   }
}

int rtc_iniciar(void)
{
   if (sListo) {
      return 0;
   }
   uint64_t t0 = plat_ms();
   int r;
   mbedtls_entropy_init(&sEntropia);
   mbedtls_ctr_drbg_init(&sAzar);
   static const char pers[] = "uforce-webrtc";
   if ((r = mbedtls_ctr_drbg_seed(&sAzar, mbedtls_entropy_func, &sEntropia, (const unsigned char *)pers,
                                  sizeof(pers) - 1)) != 0) {
      error_texto("ctr_drbg_seed", r);
      return -1;
   }
   mbedtls_pk_init(&sClave);
   if ((r = mbedtls_pk_setup(&sClave, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY))) != 0 ||
       (r = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(sClave), mbedtls_ctr_drbg_random, &sAzar)) !=
          0) {
      error_texto("clave ECDSA", r);
      return -1;
   }

   mbedtls_x509write_cert w;
   mbedtls_x509write_crt_init(&w);
   mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
   mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
   mbedtls_x509write_crt_set_subject_key(&w, &sClave);
   mbedtls_x509write_crt_set_issuer_key(&w, &sClave);
   mbedtls_mpi serie;
   mbedtls_mpi_init(&serie);
   uint32_t s32;
   rtc_azar(&s32, sizeof(s32));
   r = mbedtls_mpi_lset(&serie, (mbedtls_mpi_sint)((s32 & 0x7FFFFFFF) | 1));
   if (!r) {
      r = mbedtls_x509write_crt_set_serial(&w, &serie);
   }
   if (!r) {
      r = mbedtls_x509write_crt_set_subject_name(&w, "CN=UForce");
   }
   if (!r) {
      r = mbedtls_x509write_crt_set_issuer_name(&w, "CN=UForce");
   }
   if (!r) {
      r = mbedtls_x509write_crt_set_validity(&w, "20250101000000", "20351231235959");
   }
   static uint8_t der[1024];
   int n = r ? r : mbedtls_x509write_crt_der(&w, der, sizeof(der), mbedtls_ctr_drbg_random, &sAzar);
   mbedtls_x509write_crt_free(&w);
   mbedtls_mpi_free(&serie);
   if (n <= 0) {
      error_texto("certificado", n);
      return -1;
   }
   const uint8_t *inicio = der + sizeof(der) - n; // mbedTLS escribe el DER al final del bufer
   mbedtls_x509_crt_init(&sCert);
   if ((r = mbedtls_x509_crt_parse_der(&sCert, inicio, (size_t)n)) != 0) {
      error_texto("leer certificado", r);
      return -1;
   }
   huella_de(inicio, (size_t)n, sHuella);
   sListo = 1;
   plat_log("dtls: certificado propio listo en %u ms (%d bytes)", (unsigned)(plat_ms() - t0), n);
   return 0;
}

// ---- llamadas de mbedTLS ----

static int bio_enviar(void *ctx, const unsigned char *buf, size_t len)
{
   Dtls *d = ctx;
   if (d->enviar(d->ud, buf, (int)len) < 0) {
      plat_log("dtls: no se pudo mandar un datagrama de %u bytes", (unsigned)len);
   }
   return (int)len; // UDP: lo perdido se reenvia por tiempo
}

static int bio_recibir(void *ctx, unsigned char *buf, size_t len)
{
   Dtls *d = ctx;
   if (!d->pendiente) {
      return MBEDTLS_ERR_SSL_WANT_READ;
   }
   size_t n = (size_t)d->largoPendiente;
   if (n > len) {
      n = len;
   }
   memcpy(buf, d->pendiente, n);
   d->pendiente = NULL; // cada datagrama se entrega una sola vez
   return (int)n;
}

static void tiempo_poner(void *ctx, uint32_t inter, uint32_t fin)
{
   Dtls *d = ctx;
   d->tInicio = plat_ms();
   d->tInter = inter;
   d->tFinal = fin;
}

static int tiempo_leer(void *ctx)
{
   Dtls *d = ctx;
   if (d->tFinal == 0) {
      return -1;
   }
   uint64_t pasado = plat_ms() - d->tInicio;
   if (pasado >= d->tFinal) {
      return 2;
   }
   if (pasado >= d->tInter) {
      return 1;
   }
   return 0;
}

// El certificado del otro lado es autofirmado: se acepta aqui y se valida despues por su huella.
static int verificar(void *ud, mbedtls_x509_crt *crt, int prof, uint32_t *flags)
{
   (void)ud;
   (void)crt;
   (void)prof;
   *flags = 0;
   return 0;
}

static int exportar(void *p, const unsigned char *ms, const unsigned char *kb, size_t maclen, size_t keylen,
                    size_t ivlen, const unsigned char cr[32], const unsigned char sr[32],
                    mbedtls_tls_prf_types tipo)
{
   (void)kb;
   (void)maclen;
   (void)keylen;
   (void)ivlen;
   Dtls *d = p;
   memcpy(d->maestro, ms, 48);
   memcpy(d->aleatorio, cr, 32);
   memcpy(d->aleatorio + 32, sr, 32);
   d->tipoPrf = tipo;
   d->tieneMaestro = 1;
   return 0;
}

Dtls *dtls_crear(DtlsEnviar enviar, DtlsDatos datos, void *ud)
{
   if (!sListo) {
      return NULL;
   }
   Dtls *d = calloc(1, sizeof(*d));
   if (!d) {
      return NULL;
   }
   d->enviar = enviar;
   d->datos = datos;
   d->ud = ud;
   mbedtls_ssl_init(&d->ssl);
   mbedtls_ssl_config_init(&d->conf);
   int r = mbedtls_ssl_config_defaults(&d->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_DATAGRAM,
                                       MBEDTLS_SSL_PRESET_DEFAULT);
   if (r) {
      error_texto("config_defaults", r);
      dtls_destruir(d);
      return NULL;
   }
   mbedtls_ssl_conf_rng(&d->conf, mbedtls_ctr_drbg_random, &sAzar);
   mbedtls_ssl_conf_authmode(&d->conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
   mbedtls_ssl_conf_ca_chain(&d->conf, &sCert, NULL);
   mbedtls_ssl_conf_verify(&d->conf, verificar, NULL);
   if ((r = mbedtls_ssl_conf_own_cert(&d->conf, &sCert, &sClave)) != 0) {
      error_texto("own_cert", r);
      dtls_destruir(d);
      return NULL;
   }
   static const mbedtls_ssl_srtp_profile perfiles[] = {MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80,
                                                       MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32,
                                                       MBEDTLS_TLS_SRTP_UNSET};
   if ((r = mbedtls_ssl_conf_dtls_srtp_protection_profiles(&d->conf, perfiles)) != 0) {
      error_texto("srtp_profiles", r);
      dtls_destruir(d);
      return NULL;
   }
   mbedtls_ssl_conf_export_keys_ext_cb(&d->conf, exportar, d);
   mbedtls_ssl_conf_min_version(&d->conf, MBEDTLS_SSL_MAJOR_VERSION_3, MBEDTLS_SSL_MINOR_VERSION_3); // DTLS 1.2
   // Reenvios del handshake a 1, 2, 4 y 8 s; despues se rinde.
   mbedtls_ssl_conf_handshake_timeout(&d->conf, 1000, 8000);
   if ((r = mbedtls_ssl_setup(&d->ssl, &d->conf)) != 0) {
      error_texto("ssl_setup", r);
      dtls_destruir(d);
      return NULL;
   }
   mbedtls_ssl_set_bio(&d->ssl, d, bio_enviar, bio_recibir, NULL);
   mbedtls_ssl_set_timer_cb(&d->ssl, d, tiempo_poner, tiempo_leer);
   // Registros de menos de 1200 bytes, como los navegadores (caben en cualquier ruta, PPPoE incluido).
   mbedtls_ssl_set_mtu(&d->ssl, 1200);
   return d;
}

static int igual_sin_mayusculas(const char *a, const char *b)
{
   for (;; a++, b++) {
      char x = *a, y = *b;
      if (x >= 'a' && x <= 'z') {
         x -= 32;
      }
      if (y >= 'a' && y <= 'z') {
         y -= 32;
      }
      if (x != y) {
         return 0;
      }
      if (!x) {
         return 1;
      }
   }
}

static int terminar_handshake(Dtls *d)
{
   const mbedtls_x509_crt *par = mbedtls_ssl_get_peer_cert(&d->ssl);
   if (!par) {
      plat_log("dtls: el otro lado no mando certificado");
      return -1;
   }
   char h[100];
   huella_de(par->raw.p, par->raw.len, h);
   if (!igual_sin_mayusculas(h, d->huellaRemota)) {
      plat_log("dtls: la huella del certificado no coincide con la del SDP (%.20s... contra %.20s...)", h,
               d->huellaRemota);
      return -1;
   }
   mbedtls_dtls_srtp_info info;
   mbedtls_ssl_get_dtls_srtp_negotiation_result(&d->ssl, &info);
   if (info.chosen_dtls_srtp_profile == MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_80) {
      d->perfil = 1;
   } else if (info.chosen_dtls_srtp_profile == MBEDTLS_TLS_SRTP_AES128_CM_HMAC_SHA1_32) {
      d->perfil = 2;
   } else {
      plat_log("dtls: el servidor no eligio un perfil SRTP que conozca (%d)", (int)info.chosen_dtls_srtp_profile);
      return -1;
   }
   if (!d->tieneMaestro) {
      plat_log("dtls: mbedTLS no entrego el secreto maestro");
      return -1;
   }
   int r = mbedtls_ssl_tls_prf(d->tipoPrf, d->maestro, sizeof(d->maestro), "EXTRACTOR-dtls_srtp", d->aleatorio,
                               sizeof(d->aleatorio), d->material, sizeof(d->material));
   if (r) {
      error_texto("tls_prf", r);
      return -1;
   }
   return 0;
}

static int paso(Dtls *d)
{
   if (d->estado == 1) {
      int r = mbedtls_ssl_handshake(&d->ssl);
      if (r == 0) {
         if (terminar_handshake(d) < 0) {
            d->estado = -1;
            return -1;
         }
         d->estado = 2;
         plat_log("dtls: conectado (%s, SRTP %s)", mbedtls_ssl_get_ciphersuite(&d->ssl),
                  d->perfil == 1 ? "AES128_CM_HMAC_SHA1_80" : "AES128_CM_HMAC_SHA1_32");
      } else if (r != MBEDTLS_ERR_SSL_WANT_READ && r != MBEDTLS_ERR_SSL_WANT_WRITE) {
         error_texto("handshake", r);
         d->estado = -1;
         return -1;
      }
   }
   if (d->estado == 2) {
      for (;;) {
         int r = mbedtls_ssl_read(&d->ssl, d->lectura, sizeof(d->lectura));
         if (r > 0) {
            d->datos(d->ud, d->lectura, r);
            continue;
         }
         if (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {
            break;
         }
         if (r == 0 || r == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
            plat_log("dtls: el otro lado cerro la conexion");
            d->estado = -1;
            return -1;
         }
         error_texto("read", r); // un registro malo se descarta; no es fatal
         break;
      }
   }
   return 0;
}

int dtls_empezar(Dtls *d, const char *huellaRemota)
{
   snprintf(d->huellaRemota, sizeof(d->huellaRemota), "%s", huellaRemota);
   d->estado = 1;
   return paso(d);
}

int dtls_recibir(Dtls *d, const uint8_t *dat, int n)
{
   if (d->estado <= 0) {
      return d->estado;
   }
   d->pendiente = dat;
   d->largoPendiente = n;
   int r = paso(d);
   d->pendiente = NULL;
   return r;
}

int dtls_tiempo(Dtls *d)
{
   if (d->estado == 1 && tiempo_leer(d) == 2) {
      return paso(d);
   }
   return d->estado < 0 ? -1 : 0;
}

int dtls_conectado(const Dtls *d)
{
   return d && d->estado == 2;
}

int dtls_escribir(Dtls *d, const uint8_t *dat, int n)
{
   if (d->estado != 2) {
      return -1;
   }
   int r = mbedtls_ssl_write(&d->ssl, dat, (size_t)n);
   if (r < 0) {
      error_texto("write", r);
   }
   return r;
}

int dtls_claves_srtp(const Dtls *d, uint8_t clienteClave[16], uint8_t clienteSal[14], uint8_t servidorClave[16],
                     uint8_t servidorSal[14], int *perfil)
{
   if (d->estado != 2) {
      return -1;
   }
   // RFC 5764 4.2: clave del cliente, clave del servidor, sal del cliente, sal del servidor
   memcpy(clienteClave, d->material, 16);
   memcpy(servidorClave, d->material + 16, 16);
   memcpy(clienteSal, d->material + 32, 14);
   memcpy(servidorSal, d->material + 46, 14);
   *perfil = d->perfil;
   return 0;
}

const char *dtls_suite(const Dtls *d)
{
   return d->estado == 2 ? mbedtls_ssl_get_ciphersuite(&d->ssl) : "";
}

void dtls_destruir(Dtls *d)
{
   if (!d) {
      return;
   }
   if (d->estado == 2) {
      mbedtls_ssl_close_notify(&d->ssl);
   }
   mbedtls_ssl_free(&d->ssl);
   mbedtls_ssl_config_free(&d->conf);
   free(d);
}
