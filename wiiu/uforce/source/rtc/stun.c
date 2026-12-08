#include "stun.h"

#include "bytes.h"

#include <mbedtls/md.h>
#include <string.h>

#define COOKIE 0x2112A442u

enum
{
   A_MAPPED = 0x0001,
   A_MI = 0x0008,
   A_ERROR = 0x0009,
   A_XOR_MAPPED = 0x0020,
   A_FINGERPRINT = 0x8028,
};

uint32_t stun_crc32(const uint8_t *d, int n)
{
   static uint32_t tabla[256];
   static int lista;
   if (!lista) {
      for (uint32_t i = 0; i < 256; i++) {
         uint32_t c = i;
         for (int k = 0; k < 8; k++) {
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
         }
         tabla[i] = c;
      }
      lista = 1;
   }
   uint32_t c = 0xFFFFFFFFu;
   for (int i = 0; i < n; i++) {
      c = tabla[(c ^ d[i]) & 0xFF] ^ (c >> 8);
   }
   return c ^ 0xFFFFFFFFu;
}

static void hmac_sha1(const char *clave, const uint8_t *d, int n, uint8_t out[20])
{
   mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA1), (const unsigned char *)clave, strlen(clave), d,
                   (size_t)n, out);
}

int stun_parece(const uint8_t *d, int n)
{
   return n >= 20 && (d[0] & 0xC0) == 0 && rd32(d + 4) == COOKIE && (rd16(d + 2) & 3) == 0 &&
          20 + rd16(d + 2) <= n;
}

int stun_leer(const uint8_t *d, int n, StunMsg *m)
{
   memset(m, 0, sizeof(*m));
   m->posIntegridad = -1;
   if (!stun_parece(d, n)) {
      return -1;
   }
   m->tipo = rd16(d);
   memcpy(m->tid, d + 8, 12);
   int fin = 20 + rd16(d + 2);
   int p = 20;
   while (p + 4 <= fin) {
      uint16_t t = rd16(d + p);
      uint16_t l = rd16(d + p + 2);
      const uint8_t *v = d + p + 4;
      if (p + 4 + l > fin) {
         return -1;
      }
      switch (t) {
      case STUN_A_USERNAME:
         m->usuario = v;
         m->largoUsuario = l;
         break;
      case STUN_A_PRIORITY:
         if (l >= 4) {
            m->prioridad = rd32(v);
         }
         break;
      case STUN_A_USE_CANDIDATE:
         m->usaCandidato = 1;
         break;
      case STUN_A_ICE_CONTROLLING:
         m->rol = 1;
         break;
      case STUN_A_ICE_CONTROLLED:
         m->rol = 2;
         break;
      case A_ERROR:
         if (l >= 4) {
            m->codigoError = (v[2] & 7) * 100 + v[3];
         }
         break;
      case A_XOR_MAPPED:
         if (l >= 8 && v[1] == 1) {
            m->tieneMapeada = 1;
            m->puertoMapeado = (uint16_t)(rd16(v + 2) ^ (COOKIE >> 16));
            m->ipMapeada = rd32(v + 4) ^ COOKIE;
         }
         break;
      case A_MAPPED:
         if (l >= 8 && v[1] == 1 && !m->tieneMapeada) {
            m->tieneMapeada = 1;
            m->puertoMapeado = rd16(v + 2);
            m->ipMapeada = rd32(v + 4);
         }
         break;
      case A_MI:
         if (m->posIntegridad < 0 && l == 20) {
            m->posIntegridad = p;
         }
         break;
      }
      p += 4 + ((l + 3) & ~3);
   }
   return 0;
}

int stun_integridad_ok(const uint8_t *d, int n, const StunMsg *m, const char *clave)
{
   (void)n;
   if (m->posIntegridad < 0 || m->posIntegridad > STUN_MAX) {
      return 0;
   }
   uint8_t copia[STUN_MAX];
   int p = m->posIntegridad;
   memcpy(copia, d, (size_t)p);
   // el largo del encabezado se cuenta como si el mensaje terminara justo despues de MESSAGE-INTEGRITY
   wr16(copia + 2, (uint16_t)(p + 24 - 20));
   uint8_t mac[20];
   hmac_sha1(clave, copia, p, mac);
   return memcmp(mac, d + p + 4, 20) == 0;
}

void stun_empezar(StunArmado *s, uint16_t tipo, const uint8_t tid[12])
{
   wr16(s->b, tipo);
   wr16(s->b + 2, 0);
   wr32(s->b + 4, COOKIE);
   memcpy(s->b + 8, tid, 12);
   s->n = 20;
}

void stun_attr(StunArmado *s, uint16_t tipo, const void *v, int n)
{
   int relleno = (n + 3) & ~3;
   if (s->n + 4 + relleno > STUN_MAX) {
      return;
   }
   wr16(s->b + s->n, tipo);
   wr16(s->b + s->n + 2, (uint16_t)n);
   if (n) {
      memcpy(s->b + s->n + 4, v, (size_t)n);
   }
   memset(s->b + s->n + 4 + n, 0, (size_t)(relleno - n));
   s->n += 4 + relleno;
   wr16(s->b + 2, (uint16_t)(s->n - 20));
}

void stun_attr32(StunArmado *s, uint16_t tipo, uint32_t v)
{
   uint8_t b[4];
   wr32(b, v);
   stun_attr(s, tipo, b, 4);
}

void stun_attr64(StunArmado *s, uint16_t tipo, uint64_t v)
{
   uint8_t b[8];
   wr32(b, (uint32_t)(v >> 32));
   wr32(b + 4, (uint32_t)v);
   stun_attr(s, tipo, b, 8);
}

void stun_attr_xor_dir(StunArmado *s, uint32_t ip, uint16_t puerto)
{
   uint8_t v[8] = {0, 1};
   wr16(v + 2, (uint16_t)(puerto ^ (COOKIE >> 16)));
   wr32(v + 4, ip ^ COOKIE);
   stun_attr(s, A_XOR_MAPPED, v, 8);
}

void stun_terminar(StunArmado *s, const char *clave, int huella)
{
   if (clave) {
      wr16(s->b + 2, (uint16_t)(s->n + 24 - 20));
      uint8_t mac[20];
      hmac_sha1(clave, s->b, s->n, mac);
      stun_attr(s, A_MI, mac, 20);
   }
   if (huella) {
      wr16(s->b + 2, (uint16_t)(s->n + 8 - 20));
      stun_attr32(s, A_FINGERPRINT, stun_crc32(s->b, s->n) ^ 0x5354554Eu);
   }
}
