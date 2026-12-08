#include "sctp.h"

#include "bytes.h"
#include "dtls.h"
#include "plat.h"

#include <stdlib.h>
#include <string.h>

#define TROZO_MAX 1024      // bytes de usuario por trozo DATA (el paquete cabe en un registro DTLS de 1200)
#define MAX_PENDIENTES 512  // trozos mandados sin confirmar
#define MAX_FUERA 512       // trozos recibidos fuera de orden
#define MAX_ARMADOS 16      // flujos con un mensaje a medio reensamblar
#define MAX_FLUJOS 16       // flujos de salida con numero de secuencia propio
#define VENTANA (512 * 1024)
#define MENSAJE_MAX (256 * 1024)
#define RTO_INICIAL 1000
#define RTO_MAXIMO 8000

enum
{
   C_DATA = 0,
   C_INIT = 1,
   C_INIT_ACK = 2,
   C_SACK = 3,
   C_HEARTBEAT = 4,
   C_HEARTBEAT_ACK = 5,
   C_ABORT = 6,
   C_SHUTDOWN = 7,
   C_SHUTDOWN_ACK = 8,
   C_ERROR = 9,
   C_COOKIE_ECHO = 10,
   C_COOKIE_ACK = 11,
   C_SHUTDOWN_COMPLETE = 14,
};

typedef struct
{
   uint32_t tsn;
   uint8_t *trozo; // trozo DATA completo (con relleno)
   int largo;
   uint64_t enviado;
   int reenvios, faltas, confirmado;
} Pendiente;

typedef struct
{
   uint32_t tsn;
   uint16_t sid;
   uint32_t ppid;
   uint8_t banderas;
   uint8_t *datos;
   int largo;
} Fuera;

typedef struct
{
   int activo;
   uint16_t sid;
   uint32_t ppid;
   uint8_t *d;
   int n, cap;
} Armado;

struct Sctp
{
   SctpEventos ev;
   uint16_t puerto;
   int estado;
   uint32_t miEtiqueta, suEtiqueta;
   uint32_t miTsnInicial, miTsn;
   uint32_t suTsnInicial, suTsnAcum;
   int tieneSuTsn;
   uint32_t suVentana;
   uint8_t *galleta;
   int largoGalleta;
   uint64_t tReintento;
   int reintentos;
   uint32_t rto;
   int avisarAbierta;
   struct
   {
      uint16_t sid, ssn;
   } flujos[MAX_FLUJOS];
   int nFlujos;
   Pendiente pend[MAX_PENDIENTES];
   int nPend;
   Fuera fuera[MAX_FUERA];
   int nFuera;
   Armado armados[MAX_ARMADOS];
   uint8_t paquete[1500];
   uint32_t malos;
};

// ---- utilidades ----

uint32_t sctp_crc32c(const uint8_t *d, int n)
{
   static uint32_t tabla[256];
   static int lista;
   if (!lista) {
      for (uint32_t i = 0; i < 256; i++) {
         uint32_t c = i;
         for (int k = 0; k < 8; k++) {
            c = (c & 1) ? 0x82F63B78u ^ (c >> 1) : c >> 1;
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

// Comparaciones de TSN con aritmetica de numeros de serie (RFC 1982).
static int tsn_menor(uint32_t a, uint32_t b)
{
   return (int32_t)(a - b) < 0;
}

static int tsn_menor_igual(uint32_t a, uint32_t b)
{
   return (int32_t)(a - b) <= 0;
}

static uint32_t aleatorio_no_cero(void)
{
   uint32_t v = 0;
   while (v == 0) {
      rtc_azar(&v, sizeof(v));
   }
   return v;
}

static void mandar(Sctp *s, uint32_t etiqueta, const uint8_t *trozos, int largo)
{
   if (12 + largo > (int)sizeof(s->paquete)) {
      plat_log("sctp: paquete de %d bytes no cabe", largo);
      return;
   }
   uint8_t *p = s->paquete;
   wr16(p, s->puerto);
   wr16(p + 2, s->puerto);
   wr32(p + 4, etiqueta);
   wr32(p + 8, 0);
   memcpy(p + 12, trozos, (size_t)largo);
   // CRC32c en little-endian, como usrsctp, pion y el ejemplo de RFC 4960
   wr32le(p + 8, sctp_crc32c(p, 12 + largo));
   s->ev.salida(s->ev.ud, p, 12 + largo);
}

// ---- asociacion ----

Sctp *sctp_crear(const SctpEventos *ev, uint16_t puerto)
{
   Sctp *s = calloc(1, sizeof(*s));
   if (!s) {
      return NULL;
   }
   s->ev = *ev;
   s->puerto = puerto;
   s->miEtiqueta = aleatorio_no_cero();
   s->miTsnInicial = aleatorio_no_cero();
   s->miTsn = s->miTsnInicial;
   s->rto = RTO_INICIAL;
   s->suVentana = VENTANA;
   return s;
}

static void mandar_init(Sctp *s)
{
   uint8_t c[20];
   c[0] = C_INIT;
   c[1] = 0;
   wr16(c + 2, 20);
   wr32(c + 4, s->miEtiqueta);
   wr32(c + 8, VENTANA);
   wr16(c + 12, 65535); // flujos de salida
   wr16(c + 14, 65535); // flujos de entrada
   wr32(c + 16, s->miTsnInicial);
   mandar(s, 0, c, 20);
}

static void mandar_cookie_echo(Sctp *s)
{
   uint8_t c[4 + 512];
   int largo = 4 + s->largoGalleta;
   if (largo > (int)sizeof(c)) {
      return;
   }
   c[0] = C_COOKIE_ECHO;
   c[1] = 0;
   wr16(c + 2, (uint16_t)largo);
   memcpy(c + 4, s->galleta, (size_t)s->largoGalleta);
   int relleno = (largo + 3) & ~3;
   memset(c + largo, 0, (size_t)(relleno - largo));
   mandar(s, s->suEtiqueta, c, relleno);
}

void sctp_conectar(Sctp *s)
{
   s->estado = 1;
   s->reintentos = 0;
   s->tReintento = plat_ms();
   mandar_init(s);
}

static void quedar_abierta(Sctp *s)
{
   if (s->estado != 3) {
      s->estado = 3;
      s->rto = RTO_INICIAL;
      s->avisarAbierta = 1;
      plat_log("sctp: asociacion establecida");
   }
}

static void recibir_init(Sctp *s, const uint8_t *v, int largo)
{
   if (largo < 16) {
      return;
   }
   if (s->estado == 3) {
      plat_log("sctp: INIT con la asociacion ya abierta (reinicio del otro lado), se ignora");
      return;
   }
   s->suEtiqueta = rd32(v);
   s->suVentana = rd32(v + 4);
   s->suTsnInicial = rd32(v + 12);
   s->suTsnAcum = s->suTsnInicial - 1;
   s->tieneSuTsn = 1;
   // INIT-ACK con nuestra misma etiqueta (RFC 4960 5.2.1) y una galleta con lo del otro lado
   uint8_t c[44];
   c[0] = C_INIT_ACK;
   c[1] = 0;
   wr16(c + 2, 44);
   wr32(c + 4, s->miEtiqueta);
   wr32(c + 8, VENTANA);
   wr16(c + 12, 65535);
   wr16(c + 14, 65535);
   wr32(c + 16, s->miTsnInicial);
   wr16(c + 20, 7); // State Cookie
   wr16(c + 22, 4 + 20);
   memcpy(c + 24, "GRNU", 4);
   wr32(c + 28, s->miEtiqueta);
   wr32(c + 32, s->suEtiqueta);
   wr32(c + 36, s->suTsnInicial);
   wr32(c + 40, s->suVentana);
   mandar(s, s->suEtiqueta, c, 44);
   plat_log("sctp: INIT recibido, INIT-ACK mandado");
}

static void recibir_init_ack(Sctp *s, const uint8_t *v, int largo)
{
   if (s->estado != 1 || largo < 16) {
      return;
   }
   s->suEtiqueta = rd32(v);
   s->suVentana = rd32(v + 4);
   s->suTsnInicial = rd32(v + 12);
   s->suTsnAcum = s->suTsnInicial - 1;
   s->tieneSuTsn = 1;
   int p = 16;
   while (p + 4 <= largo) {
      uint16_t t = rd16(v + p), l = rd16(v + p + 2);
      if (l < 4 || p + l > largo) {
         break;
      }
      if (t == 7) {
         free(s->galleta);
         s->largoGalleta = l - 4;
         s->galleta = malloc((size_t)s->largoGalleta + 1);
         if (s->galleta) {
            memcpy(s->galleta, v + p + 4, (size_t)s->largoGalleta);
         }
      }
      p += (l + 3) & ~3;
   }
   if (!s->galleta) {
      plat_log("sctp: INIT-ACK sin galleta");
      return;
   }
   s->estado = 2;
   s->reintentos = 0;
   s->tReintento = plat_ms();
   s->rto = RTO_INICIAL;
   mandar_cookie_echo(s);
   plat_log("sctp: INIT-ACK recibido, COOKIE-ECHO mandado");
}

static void recibir_cookie_echo(Sctp *s, const uint8_t *v, int largo)
{
   if (largo < 20 || memcmp(v, "GRNU", 4) != 0 || rd32(v + 4) != s->miEtiqueta) {
      plat_log("sctp: COOKIE-ECHO con una galleta que no es nuestra");
      return;
   }
   if (!s->tieneSuTsn) {
      s->suEtiqueta = rd32(v + 8);
      s->suTsnInicial = rd32(v + 12);
      s->suTsnAcum = s->suTsnInicial - 1;
      s->suVentana = rd32(v + 16);
      s->tieneSuTsn = 1;
   }
   uint8_t c[4] = {C_COOKIE_ACK, 0, 0, 4};
   mandar(s, s->suEtiqueta, c, 4);
   quedar_abierta(s);
}

// ---- datos que llegan ----

static Armado *armado_de(Sctp *s, uint16_t sid, int empezar)
{
   Armado *libre = NULL;
   for (int i = 0; i < MAX_ARMADOS; i++) {
      if (s->armados[i].activo && s->armados[i].sid == sid) {
         if (empezar) {
            s->armados[i].n = 0;
         }
         return &s->armados[i];
      }
      if (!s->armados[i].activo && !libre) {
         libre = &s->armados[i];
      }
   }
   if (!empezar || !libre) {
      return NULL;
   }
   libre->activo = 1;
   libre->sid = sid;
   libre->n = 0;
   return libre;
}

static void entregar(Sctp *s, uint16_t sid, uint32_t ppid, uint8_t banderas, const uint8_t *d, int n)
{
   int b = banderas & 2, e = banderas & 1;
   if (b && e) {
      s->ev.mensaje(s->ev.ud, sid, ppid, d, n);
      return;
   }
   Armado *a = armado_de(s, sid, b);
   if (!a) {
      return; // un pedazo sin su principio
   }
   a->ppid = ppid;
   if (a->n + n > MENSAJE_MAX) {
      plat_log("sctp: mensaje de mas de %d bytes en el flujo %u, se tira", MENSAJE_MAX, sid);
      a->activo = 0;
      return;
   }
   if (a->n + n > a->cap) {
      int cap = (a->n + n) * 2;
      uint8_t *nd = realloc(a->d, (size_t)cap);
      if (!nd) {
         a->activo = 0;
         return;
      }
      a->d = nd;
      a->cap = cap;
   }
   memcpy(a->d + a->n, d, (size_t)n);
   a->n += n;
   if (e) {
      a->activo = 0;
      s->ev.mensaje(s->ev.ud, sid, a->ppid, a->d, a->n);
   }
}

static void drenar_fuera(Sctp *s)
{
   int hubo = 1;
   while (hubo) {
      hubo = 0;
      for (int i = 0; i < s->nFuera; i++) {
         if (s->fuera[i].tsn == s->suTsnAcum + 1) {
            Fuera f = s->fuera[i];
            s->fuera[i] = s->fuera[--s->nFuera];
            s->suTsnAcum = f.tsn;
            entregar(s, f.sid, f.ppid, f.banderas, f.datos, f.largo);
            free(f.datos);
            hubo = 1;
            break;
         }
      }
   }
   // lo que quedo atras (duplicados) se tira
   for (int i = 0; i < s->nFuera;) {
      if (tsn_menor_igual(s->fuera[i].tsn, s->suTsnAcum)) {
         free(s->fuera[i].datos);
         s->fuera[i] = s->fuera[--s->nFuera];
      } else {
         i++;
      }
   }
}

static void recibir_data(Sctp *s, uint8_t banderas, const uint8_t *v, int largo)
{
   if (largo < 12 || !s->tieneSuTsn) {
      return;
   }
   uint32_t tsn = rd32(v);
   uint16_t sid = rd16(v + 4);
   uint32_t ppid = rd32(v + 8);
   const uint8_t *d = v + 12;
   int n = largo - 12;
   if (tsn_menor_igual(tsn, s->suTsnAcum)) {
      return; // duplicado
   }
   if (tsn == s->suTsnAcum + 1) {
      s->suTsnAcum = tsn;
      entregar(s, sid, ppid, banderas, d, n);
      drenar_fuera(s);
      return;
   }
   for (int i = 0; i < s->nFuera; i++) {
      if (s->fuera[i].tsn == tsn) {
         return;
      }
   }
   if (s->nFuera >= MAX_FUERA) {
      return; // sin lugar: el otro lo reenviara
   }
   uint8_t *copia = malloc(n > 0 ? (size_t)n : 1);
   if (!copia) {
      return;
   }
   memcpy(copia, d, (size_t)n);
   Fuera *f = &s->fuera[s->nFuera++];
   f->tsn = tsn;
   f->sid = sid;
   f->ppid = ppid;
   f->banderas = banderas;
   f->datos = copia;
   f->largo = n;
}

static int comparar_u32(const void *a, const void *b)
{
   uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
   return x < y ? -1 : x > y;
}

static void mandar_sack(Sctp *s)
{
   uint8_t c[16 + 4 * 32];
   // huecos: los TSN fuera de orden como distancias desde el acumulado, juntados en bloques seguidos
   static uint32_t dist[MAX_FUERA];
   int nd = 0;
   for (int i = 0; i < s->nFuera; i++) {
      dist[nd++] = s->fuera[i].tsn - s->suTsnAcum;
   }
   qsort(dist, (size_t)nd, sizeof(dist[0]), comparar_u32);
   int nb = 0;
   for (int i = 0; i < nd && nb < 32;) {
      uint32_t ini = dist[i], fin = dist[i];
      i++;
      while (i < nd && dist[i] == fin + 1) {
         fin = dist[i++];
      }
      if (fin > 0xFFFF) {
         break;
      }
      wr16(c + 16 + 4 * nb, (uint16_t)ini);
      wr16(c + 18 + 4 * nb, (uint16_t)fin);
      nb++;
   }
   c[0] = C_SACK;
   c[1] = 0;
   wr16(c + 2, (uint16_t)(16 + 4 * nb));
   wr32(c + 4, s->suTsnAcum);
   wr32(c + 8, VENTANA);
   wr16(c + 12, (uint16_t)nb);
   wr16(c + 14, 0);
   mandar(s, s->suEtiqueta, c, 16 + 4 * nb);
}

// ---- confirmaciones de lo que mandamos ----

static void reenviar(Sctp *s, Pendiente *p, uint64_t ahora)
{
   p->enviado = ahora;
   p->reenvios++;
   p->faltas = 0;
   mandar(s, s->suEtiqueta, p->trozo, p->largo);
}

static void recibir_sack(Sctp *s, const uint8_t *v, int largo)
{
   if (largo < 12) {
      return;
   }
   uint32_t acum = rd32(v);
   s->suVentana = rd32(v + 4);
   int ng = rd16(v + 8);
   int avanzo = 0;
   int quitar = 0;
   while (quitar < s->nPend && tsn_menor_igual(s->pend[quitar].tsn, acum)) {
      free(s->pend[quitar].trozo);
      quitar++;
   }
   if (quitar) {
      memmove(s->pend, s->pend + quitar, (size_t)(s->nPend - quitar) * sizeof(s->pend[0]));
      s->nPend -= quitar;
      avanzo = 1;
   }
   uint32_t mayor = acum;
   for (int g = 0; g < ng && 12 + 4 * g + 4 <= largo; g++) {
      uint32_t ini = acum + rd16(v + 12 + 4 * g), fin = acum + rd16(v + 14 + 4 * g);
      for (int i = 0; i < s->nPend; i++) {
         if (tsn_menor_igual(ini, s->pend[i].tsn) && tsn_menor_igual(s->pend[i].tsn, fin)) {
            s->pend[i].confirmado = 1;
         }
      }
      if (tsn_menor(mayor, fin)) {
         mayor = fin;
      }
   }
   uint64_t ahora = plat_ms();
   for (int i = 0; i < s->nPend; i++) {
      Pendiente *p = &s->pend[i];
      if (!p->confirmado && tsn_menor(p->tsn, mayor) && ++p->faltas == 3) {
         reenviar(s, p, ahora); // reenvio rapido
      }
   }
   if (avanzo) {
      s->rto = RTO_INICIAL;
   }
}

// ---- entrada ----

void sctp_recibir(Sctp *s, const uint8_t *d, int n)
{
   if (n < 16) {
      return;
   }
   uint32_t suma = rd32le(d + 8);
   static uint8_t copia[65536];
   if (n > (int)sizeof(copia)) {
      return;
   }
   memcpy(copia, d, (size_t)n);
   wr32(copia + 8, 0);
   if (sctp_crc32c(copia, n) != suma) {
      if (s->malos++ < 5) {
         plat_log("sctp: paquete con suma CRC32c mala, se tira");
      }
      return;
   }
   uint32_t etiqueta = rd32(d + 4);
   int hayDatos = 0;
   int p = 12;
   while (p + 4 <= n) {
      uint8_t tipo = d[p], banderas = d[p + 1];
      int largo = rd16(d + p + 2);
      if (largo < 4 || p + largo > n) {
         break;
      }
      const uint8_t *v = d + p + 4;
      int lv = largo - 4;
      if (tipo == C_INIT) {
         if (etiqueta == 0) {
            recibir_init(s, v, lv);
         }
         break; // INIT va solo en su paquete
      }
      int etiquetaBuena = etiqueta == s->miEtiqueta ||
                          ((tipo == C_ABORT || tipo == C_SHUTDOWN_COMPLETE) && (banderas & 1) &&
                           etiqueta == s->suEtiqueta);
      if (!etiquetaBuena) {
         if (s->malos++ < 5) {
            plat_log("sctp: etiqueta de verificacion ajena (trozo %u), se tira", tipo);
         }
         break;
      }
      switch (tipo) {
      case C_DATA:
         recibir_data(s, banderas, v, lv);
         hayDatos = 1;
         break;
      case C_INIT_ACK:
         recibir_init_ack(s, v, lv);
         break;
      case C_COOKIE_ECHO:
         recibir_cookie_echo(s, v, lv);
         break;
      case C_COOKIE_ACK:
         if (s->estado == 2) {
            quedar_abierta(s);
         }
         break;
      case C_SACK:
         recibir_sack(s, v, lv);
         break;
      case C_HEARTBEAT: {
         uint8_t c[4 + 256];
         if (largo <= (int)sizeof(c)) {
            memcpy(c, d + p, (size_t)largo);
            c[0] = C_HEARTBEAT_ACK;
            c[1] = 0;
            int relleno = (largo + 3) & ~3;
            memset(c + largo, 0, (size_t)(relleno - largo));
            mandar(s, s->suEtiqueta, c, relleno);
         }
         break;
      }
      case C_HEARTBEAT_ACK:
         break;
      case C_ABORT:
         plat_log("sctp: el otro lado aborto la asociacion");
         s->estado = 4;
         return;
      case C_SHUTDOWN: {
         uint8_t c[4] = {C_SHUTDOWN_ACK, 0, 0, 4};
         mandar(s, s->suEtiqueta, c, 4);
         plat_log("sctp: el otro lado cerro la asociacion");
         s->estado = 4;
         return;
      }
      case C_SHUTDOWN_ACK:
      case C_SHUTDOWN_COMPLETE:
         s->estado = 4;
         return;
      case C_ERROR:
         plat_log("sctp: ERROR del otro lado (causa %u)", lv >= 2 ? rd16(v) : 0);
         break;
      default:
         if ((tipo >> 6) == 0) {
            p = n; // "parar y descartar"
            continue;
         }
         break; // "saltar"
      }
      p += (largo + 3) & ~3;
   }
   if (hayDatos && s->estado >= 2) {
      mandar_sack(s);
   }
   if (s->avisarAbierta) {
      s->avisarAbierta = 0;
      s->ev.abierta(s->ev.ud);
   }
}

void sctp_tiempo(Sctp *s)
{
   uint64_t ahora = plat_ms();
   if ((s->estado == 1 || s->estado == 2) && ahora - s->tReintento >= s->rto) {
      if (++s->reintentos > 8) {
         plat_log("sctp: el otro lado no contesta el %s", s->estado == 1 ? "INIT" : "COOKIE-ECHO");
         s->estado = 4;
         return;
      }
      s->tReintento = ahora;
      s->rto = s->rto * 2 > RTO_MAXIMO ? RTO_MAXIMO : s->rto * 2;
      if (s->estado == 1) {
         mandar_init(s);
      } else {
         mandar_cookie_echo(s);
      }
      return;
   }
   if (s->estado != 3 || s->nPend == 0) {
      return;
   }
   // T3: si lo mas viejo sin confirmar ya espero un RTO, se reenvia todo lo no confirmado
   Pendiente *viejo = NULL;
   for (int i = 0; i < s->nPend; i++) {
      if (!s->pend[i].confirmado) {
         viejo = &s->pend[i];
         break;
      }
   }
   if (!viejo || ahora - viejo->enviado < s->rto) {
      return;
   }
   if (viejo->reenvios >= 12) {
      plat_log("sctp: el otro lado dejo de confirmar (TSN %u)", (unsigned)viejo->tsn);
      s->estado = 4;
      return;
   }
   int n = 0;
   for (int i = 0; i < s->nPend && n < 16; i++) {
      if (!s->pend[i].confirmado) {
         reenviar(s, &s->pend[i], ahora);
         n++;
      }
   }
   s->rto = s->rto * 2 > RTO_MAXIMO ? RTO_MAXIMO : s->rto * 2;
}

// ---- salida ----

static uint16_t siguiente_ssn(Sctp *s, uint16_t sid)
{
   for (int i = 0; i < s->nFlujos; i++) {
      if (s->flujos[i].sid == sid) {
         return s->flujos[i].ssn++;
      }
   }
   if (s->nFlujos < MAX_FLUJOS) {
      s->flujos[s->nFlujos].sid = sid;
      s->flujos[s->nFlujos].ssn = 1;
      s->nFlujos++;
   }
   return 0;
}

int sctp_enviar(Sctp *s, uint16_t sid, uint32_t ppid, const uint8_t *d, int n)
{
   if (s->estado != 3) {
      return -1;
   }
   int partes = n <= 0 ? 1 : (n + TROZO_MAX - 1) / TROZO_MAX;
   if (s->nPend + partes > MAX_PENDIENTES) {
      plat_log("sctp: demasiado sin confirmar, se tira un mensaje del flujo %u", sid);
      return -1;
   }
   uint16_t ssn = siguiente_ssn(s, sid);
   uint64_t ahora = plat_ms();
   for (int i = 0; i < partes; i++) {
      int off = i * TROZO_MAX;
      int m = n - off < TROZO_MAX ? n - off : TROZO_MAX;
      if (m < 0) {
         m = 0;
      }
      int largo = 16 + m;
      int relleno = (largo + 3) & ~3;
      uint8_t *t = malloc((size_t)relleno);
      if (!t) {
         return -1;
      }
      t[0] = C_DATA;
      t[1] = (uint8_t)((i == 0 ? 2 : 0) | (i == partes - 1 ? 1 : 0));
      wr16(t + 2, (uint16_t)largo);
      wr32(t + 4, s->miTsn);
      wr16(t + 8, sid);
      wr16(t + 10, ssn);
      wr32(t + 12, ppid);
      if (m) {
         memcpy(t + 16, d + off, (size_t)m);
      }
      memset(t + largo, 0, (size_t)(relleno - largo));
      Pendiente *p = &s->pend[s->nPend++];
      memset(p, 0, sizeof(*p));
      p->tsn = s->miTsn++;
      p->trozo = t;
      p->largo = relleno;
      p->enviado = ahora;
      mandar(s, s->suEtiqueta, t, relleno);
   }
   return 0;
}

int sctp_estado(const Sctp *s)
{
   return s->estado;
}

int sctp_pendientes(const Sctp *s)
{
   return s->nPend;
}

void sctp_destruir(Sctp *s)
{
   if (!s) {
      return;
   }
   if (s->estado == 3) {
      uint8_t c[8] = {C_SHUTDOWN, 0, 0, 8};
      wr32(c + 4, s->suTsnAcum);
      mandar(s, s->suEtiqueta, c, 8);
   }
   for (int i = 0; i < s->nPend; i++) {
      free(s->pend[i].trozo);
   }
   for (int i = 0; i < s->nFuera; i++) {
      free(s->fuera[i].datos);
   }
   for (int i = 0; i < MAX_ARMADOS; i++) {
      free(s->armados[i].d);
   }
   free(s->galleta);
   free(s);
}
