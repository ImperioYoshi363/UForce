#include "srtp.h"

#include "bytes.h"

#include <string.h>

void srtp_derivar(const uint8_t clave[16], const uint8_t sal[14], uint8_t etiqueta, uint8_t *out, int n)
{
   // x = (etiqueta || indice/kdr) XOR sal, alineados a la derecha; con kdr = 0 solo cambia el byte 7.
   mbedtls_aes_context a;
   mbedtls_aes_init(&a);
   mbedtls_aes_setkey_enc(&a, clave, 128);
   uint8_t iv[16] = {0};
   memcpy(iv, sal, 14);
   iv[7] ^= etiqueta;
   uint8_t bloque[16];
   uint8_t ceros[32] = {0};
   size_t off = 0;
   mbedtls_aes_crypt_ctr(&a, (size_t)n, &off, iv, bloque, ceros, out);
   mbedtls_aes_free(&a);
}

static void preparar_mac(mbedtls_md_context_t *c, const uint8_t clave[20])
{
   mbedtls_md_init(c);
   mbedtls_md_setup(c, mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), 1);
   mbedtls_md_hmac_starts(c, clave, 20);
}

void srtp_iniciar(Srtp *s, const uint8_t clave[16], const uint8_t sal[14], int perfil)
{
   memset(s, 0, sizeof(*s));
   uint8_t k[16], a[20];
   srtp_derivar(clave, sal, 0x00, k, 16);
   mbedtls_aes_init(&s->aesRtp);
   mbedtls_aes_setkey_enc(&s->aesRtp, k, 128);
   srtp_derivar(clave, sal, 0x01, a, 20);
   preparar_mac(&s->macRtp, a);
   srtp_derivar(clave, sal, 0x02, s->salRtp, 14);
   srtp_derivar(clave, sal, 0x03, k, 16);
   mbedtls_aes_init(&s->aesRtcp);
   mbedtls_aes_setkey_enc(&s->aesRtcp, k, 128);
   srtp_derivar(clave, sal, 0x04, a, 20);
   preparar_mac(&s->macRtcp, a);
   srtp_derivar(clave, sal, 0x05, s->salRtcp, 14);
   s->etiquetaRtp = perfil == 2 ? 4 : 10;
}

void srtp_liberar(Srtp *s)
{
   mbedtls_aes_free(&s->aesRtp);
   mbedtls_aes_free(&s->aesRtcp);
   mbedtls_md_free(&s->macRtp);
   mbedtls_md_free(&s->macRtcp);
}

// IV = (sal * 2^16) XOR (SSRC * 2^64) XOR (indice * 2^16)
static void cifrar(mbedtls_aes_context *a, const uint8_t sal[14], uint32_t ssrc, uint64_t indice, uint8_t *d, int n)
{
   if (n <= 0) {
      return;
   }
   uint8_t iv[16] = {0};
   memcpy(iv, sal, 14);
   iv[4] ^= (uint8_t)(ssrc >> 24);
   iv[5] ^= (uint8_t)(ssrc >> 16);
   iv[6] ^= (uint8_t)(ssrc >> 8);
   iv[7] ^= (uint8_t)ssrc;
   iv[8] ^= (uint8_t)(indice >> 40);
   iv[9] ^= (uint8_t)(indice >> 32);
   iv[10] ^= (uint8_t)(indice >> 24);
   iv[11] ^= (uint8_t)(indice >> 16);
   iv[12] ^= (uint8_t)(indice >> 8);
   iv[13] ^= (uint8_t)indice;
   uint8_t bloque[16];
   size_t off = 0;
   mbedtls_aes_crypt_ctr(a, (size_t)n, &off, iv, bloque, d, d);
}

static void firmar(mbedtls_md_context_t *c, const uint8_t *d, int n, const uint8_t *extra, int ne, uint8_t out[20])
{
   mbedtls_md_hmac_reset(c);
   mbedtls_md_hmac_update(c, d, (size_t)n);
   if (ne) {
      mbedtls_md_hmac_update(c, extra, (size_t)ne);
   }
   mbedtls_md_hmac_finish(c, out);
}

int srtp_abrir_rtp(Srtp *s, uint8_t *p, int n)
{
   int t = s->etiquetaRtp;
   if (n < 12 + t) {
      return -1;
   }
   int h = 12 + 4 * (p[0] & 0x0F);
   if (p[0] & 0x10) {
      if (h + 4 > n - t) {
         return -1;
      }
      h += 4 + 4 * rd16(p + h + 2);
   }
   if (h > n - t) {
      return -1;
   }
   uint16_t seq = rd16(p + 2);
   uint32_t ssrc = rd32(p + 8);
   int i;
   for (i = 0; i < SRTP_FLUJOS; i++) {
      if (s->flujo[i].usado && s->flujo[i].ssrc == ssrc) {
         break;
      }
   }
   int nuevo = i == SRTP_FLUJOS;
   uint32_t v;
   if (nuevo) {
      v = 0;
   } else if (s->flujo[i].sl < 32768) {
      v = ((int)seq - (int)s->flujo[i].sl > 32768) ? s->flujo[i].roc - 1 : s->flujo[i].roc;
   } else {
      v = ((int)s->flujo[i].sl - 32768 > (int)seq) ? s->flujo[i].roc + 1 : s->flujo[i].roc;
   }
   uint8_t roc[4], mac[20];
   wr32(roc, v);
   firmar(&s->macRtp, p, n - t, roc, 4, mac);
   if (memcmp(mac, p + n - t, (size_t)t) != 0) {
      return -1;
   }
   if (nuevo) {
      i = s->siguienteFlujo;
      s->siguienteFlujo = (s->siguienteFlujo + 1) % SRTP_FLUJOS;
      s->flujo[i].usado = 1;
      s->flujo[i].ssrc = ssrc;
      s->flujo[i].roc = 0;
      s->flujo[i].sl = seq;
   } else if (v == s->flujo[i].roc + 1) {
      s->flujo[i].roc = v;
      s->flujo[i].sl = seq;
   } else if (v == s->flujo[i].roc && seq > s->flujo[i].sl) {
      s->flujo[i].sl = seq;
   }
   cifrar(&s->aesRtp, s->salRtp, ssrc, ((uint64_t)v << 16) | seq, p + h, n - t - h);
   return n - t;
}

int srtp_abrir_rtcp(Srtp *s, uint8_t *p, int n)
{
   if (n < 8 + 4 + 10) {
      return -1;
   }
   int fin = n - 10;
   uint8_t mac[20];
   firmar(&s->macRtcp, p, fin, NULL, 0, mac);
   if (memcmp(mac, p + fin, 10) != 0) {
      return -1;
   }
   uint32_t ei = rd32(p + fin - 4);
   int largo = fin - 4;
   if (ei & 0x80000000u) {
      cifrar(&s->aesRtcp, s->salRtcp, rd32(p + 4), ei & 0x7FFFFFFFu, p + 8, largo - 8);
   }
   return largo;
}

int srtp_cerrar_rtcp(Srtp *s, uint8_t *p, int n)
{
   uint32_t indice = s->indiceRtcp++ & 0x7FFFFFFFu;
   cifrar(&s->aesRtcp, s->salRtcp, rd32(p + 4), indice, p + 8, n - 8);
   wr32(p + n, 0x80000000u | indice);
   uint8_t mac[20];
   firmar(&s->macRtcp, p, n + 4, NULL, 0, mac);
   memcpy(p + n + 4, mac, 10);
   return n + 14;
}
