#include "entrada.h"

#include <string.h>

#define TIPO_LATIDO 2
#define TIPO_MANDO 12
#define TIPO_HAPTICA 13 // INPUT_HAPTICS_ENABLED en CloudNow
#define SALUDO 526      // 0e 02
#define VIBRACION 267   // 0b 01
#define VIBRACION_OC 17 // la otra forma de la vibracion (la de "oc" en CloudNow)

static uint16_t le16(const uint8_t *d)
{
   return (uint16_t)(d[0] | (d[1] << 8));
}

static uint32_t le32(const uint8_t *d)
{
   return (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16) | ((uint32_t)d[3] << 24);
}

static void pon_le16(uint8_t *d, uint16_t v)
{
   d[0] = (uint8_t)v;
   d[1] = (uint8_t)(v >> 8);
}

int en_saludo(const uint8_t *d, int n)
{
   if (n < 2) {
      return 0;
   }
   if (le16(d) == SALUDO) {
      int v = n >= 4 ? le16(d + 2) : 2;
      return v < 2 ? 2 : v;
   }
   // Kasumi y OpenNOW-vita tambien aceptan cualquier mensaje que empiece con 0x0e y toman la palabra entera como
   // version (siempre 3 o mas)
   return d[0] == 0x0e ? 3 : 0;
}

int en_latido(uint8_t out[4])
{
   out[0] = TIPO_LATIDO;
   out[1] = out[2] = out[3] = 0;
   return 4;
}

int en_mando(const EnMando *m, uint64_t us, int version, uint8_t out[EN_MAX])
{
   uint8_t *p = version >= 3 ? out + 12 : out;
   memset(p, 0, 38);
   pon_le16(p, TIPO_MANDO); // tipo (32 bits)
   pon_le16(p + 4, 26);     // lo que sigue
   pon_le16(p + 6, 0);      // numero de mando
   // mandos conectados (bit 0 = el 0) y "es un mando de Xbox" (bit 8), como lo marca el cliente oficial segun
   // Kasumi: sin eso puede que el juego no lo vea como un mando de Xbox de verdad
   pon_le16(p + 8, 0x0101);
   pon_le16(p + 10, 20);
   pon_le16(p + 12, m->botones);
   p[14] = m->lt;
   p[15] = m->rt;
   pon_le16(p + 16, (uint16_t)m->lx);
   pon_le16(p + 18, (uint16_t)m->ly);
   pon_le16(p + 20, (uint16_t)m->rx);
   pon_le16(p + 22, (uint16_t)m->ry);
   pon_le16(p + 26, 85); // fijo (asi lo mandan todos)
   for (int i = 0; i < 8; i++) {
      p[30 + i] = (uint8_t)(us >> (8 * i)); // la hora en little endian
   }
   if (version < 3) {
      return 38;
   }
   out[0] = 0x23;
   for (int i = 0; i < 8; i++) {
      out[1 + i] = (uint8_t)(us >> (8 * (7 - i))); // y aqui en big endian
   }
   out[9] = 0x21;
   out[10] = 0; // largo de lo que sigue, big endian
   out[11] = 38;
   return 50;
}

static void pon_be16(uint8_t *d, uint16_t v)
{
   d[0] = (uint8_t)(v >> 8);
   d[1] = (uint8_t)v;
}

static void pon_be64(uint8_t *d, uint64_t v)
{
   for (int i = 0; i < 8; i++) {
      d[i] = (uint8_t)(v >> (8 * (7 - i)));
   }
}

// La envoltura de la version 3 delante de lo que ya esta en out + 10 (suelto: 0x22, sin largo) o en out + 12 (con
// largo: 0x21). En la version 2 el mensaje va sin envoltura: se corre al principio.
static int envolver(uint8_t *out, int n, uint64_t us, int version, int suelto)
{
   int o = suelto ? 10 : 12;
   if (version < 3) {
      memmove(out, out + o, (size_t)n);
      return n;
   }
   out[0] = 0x23;
   pon_be64(out + 1, us);
   out[9] = suelto ? 0x22 : 0x21;
   if (!suelto) {
      pon_be16(out + 10, (uint16_t)n);
   }
   return o + n;
}

int en_haptica(int activa, uint64_t us, int version, uint8_t out[EN_MAX])
{
   uint8_t *p = out + 10;
   memset(p, 0, 6);
   pon_le16(p, TIPO_HAPTICA);    // tipo en little endian
   pon_be16(p + 4, activa ? 1 : 0); // y el valor en big endian, como las teclas
   return envolver(out, 6, us, version, 1);
}

int en_raton_mover(int dx, int dy, uint64_t us, int version, uint8_t out[EN_MAX])
{
   uint8_t *p = out + 12;
   dx = dx < -EN_RATON_MAX_PASO ? -EN_RATON_MAX_PASO : dx > EN_RATON_MAX_PASO ? EN_RATON_MAX_PASO : dx;
   dy = dy < -EN_RATON_MAX_PASO ? -EN_RATON_MAX_PASO : dy > EN_RATON_MAX_PASO ? EN_RATON_MAX_PASO : dy;
   memset(p, 0, 22);
   pon_le16(p, 7); // tipo en little endian; lo demas en big endian
   pon_be16(p + 4, (uint16_t)(int16_t)dx);
   pon_be16(p + 6, (uint16_t)(int16_t)dy);
   pon_be64(p + 14, us);
   return envolver(out, 22, us, version, 0);
}

int en_raton_boton(int boton, int abajo, uint64_t us, int version, uint8_t out[EN_MAX])
{
   uint8_t *p = out + 10;
   memset(p, 0, 18);
   pon_le16(p, abajo ? 8 : 9);
   p[4] = (uint8_t)boton;
   pon_be64(p + 10, us);
   return envolver(out, 18, us, version, 1);
}

int en_tecla(uint16_t vk, uint16_t scan, uint16_t mods, int abajo, uint64_t us, int version, uint8_t out[EN_MAX])
{
   uint8_t *p = out + 10;
   memset(p, 0, 18);
   pon_le16(p, abajo ? 3 : 4);
   pon_be16(p + 4, vk);
   pon_be16(p + 6, mods);
   pon_be16(p + 8, scan);
   pon_be64(p + 10, us);
   return envolver(out, 18, us, version, 1);
}

int en_tecla_de(char c, uint16_t *vk, uint16_t *scan, uint16_t *mods)
{
   // a..z en el orden del teclado de PC; los simbolos sin Shift con su tecla; los que van con Shift y su base
   static const uint8_t LETRAS[26] = {0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
                                      0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c};
   static const char SIMBOLOS[] = "-=[]\\;',./`";
   static const uint8_t SIM_SCAN[] = {0x0c, 0x0d, 0x1a, 0x1b, 0x2b, 0x27, 0x28, 0x33, 0x34, 0x35, 0x29};
   static const uint8_t SIM_VK[] = {0xbd, 0xbb, 0xdb, 0xdd, 0xdc, 0xba, 0xde, 0xbc, 0xbe, 0xbf, 0xc0};
   static const char CON_SHIFT[] = "!@#$%^&*()_+{}|:\"<>?~";
   static const char BASES[] = "1234567890-=[]\\;',./`";
   *mods = 0;
   if (c >= 'A' && c <= 'Z') {
      *mods = EN_MOD_SHIFT;
      c = (char)(c - 'A' + 'a');
   }
   if (c >= 'a' && c <= 'z') {
      *vk = (uint16_t)(c - 'a' + 'A');
      *scan = LETRAS[c - 'a'];
      return 1;
   }
   if (c >= '1' && c <= '9') {
      *vk = (uint16_t)c;
      *scan = (uint16_t)(c - '1' + 2);
      return 1;
   }
   if (c == '0') {
      *vk = '0';
      *scan = 0x0b;
      return 1;
   }
   if (c == ' ') {
      *vk = 0x20;
      *scan = 0x39;
      return 1;
   }
   for (int i = 0; SIMBOLOS[i]; i++) {
      if (c == SIMBOLOS[i]) {
         *vk = SIM_VK[i];
         *scan = SIM_SCAN[i];
         return 1;
      }
   }
   for (int i = 0; CON_SHIFT[i]; i++) {
      if (c == CON_SHIFT[i]) {
         uint16_t m;
         if (!en_tecla_de(BASES[i], vk, scan, &m)) {
            return 0;
         }
         *mods = EN_MOD_SHIFT;
         return 1;
      }
   }
   return 0;
}

// La forma de siempre: [1][largo >= 6][mando][motor chico][motor grande], palabras de 16 bits en little endian.
static int vib_comun(const uint8_t *d, int n, int o, int *mando, uint16_t *fuerte, uint16_t *debil)
{
   if (n < o + 10 || le16(d + o) != 1 || le16(d + o + 2) < 6) {
      return 0;
   }
   *mando = le16(d + o + 4);
   *debil = le16(d + o + 6);
   *fuerte = le16(d + o + 8);
   return 1;
}

// La otra: [6 + mando] .. .. [5] [banderas 0 o 1] .. .. [motor chico] [motor grande], un byte cada motor.
static int vib_oc(const uint8_t *d, int n, int o, int *mando, uint16_t *fuerte, uint16_t *debil)
{
   if (n < o + 9 || d[o] < 6 || d[o] > 9 || d[o + 3] != 5 || (d[o + 4] & ~1) != 0) {
      return 0;
   }
   *mando = d[o] - 6;
   *debil = (uint16_t)(d[o + 7] << 8);
   *fuerte = (uint16_t)(d[o + 8] << 8);
   return 1;
}

int en_vibracion(const uint8_t *d, int n, int *mando, uint16_t *fuerte, uint16_t *debil)
{
   if (n < 2) {
      return 0;
   }
   uint16_t primera = le16(d);
   if (primera == VIBRACION) {
      return vib_comun(d, n, 2, mando, fuerte, debil);
   }
   switch (d[0]) {
   case 0x22: // un mensaje suelto: [0x22][tipo, 32 bits][lo de ese tipo]
      if (n < 5) {
         return 0;
      }
      if (le32(d + 1) == VIBRACION) {
         return vib_comun(d, n, 5, mando, fuerte, debil);
      }
      if (le32(d + 1) == VIBRACION_OC) {
         return vib_oc(d, n, 5, mando, fuerte, debil);
      }
      return 0;
   case 0x20:
   case 0x21:
   case 0x23:
   case 0x24:
   case 0xFF:
      return 0; // otras envolturas: no traen vibracion
   default:
      return vib_comun(d, n, 0, mando, fuerte, debil);
   }
}
