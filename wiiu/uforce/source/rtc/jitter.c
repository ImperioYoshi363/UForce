#include "jitter.h"

#include "bytes.h"

#include <stdlib.h>
#include <string.h>

#define MAX_PAQ 3072        // paquetes guardados entre todos los cuadros
#define TAM_PAQ 1500
#define MAX_CUADROS 32
#define MAX_PAQ_CUADRO 2048
#define AU_MAX (2 * 1024 * 1024)
#define ESPERA_MS 200
#define MAX_FALTAN 256 // paquetes perdidos a los que se les sigue pidiendo reenvio
#define MAX_INTENTOS 4 // NACK por paquete (el primero y hasta 3 reintentos)
#define MAX_RELLENO 128

typedef struct
{
   uint16_t seq;
   uint8_t intentos;
   uint64_t primero, ultimo; // cuando se pidio la primera y la ultima vez
} Falta;

typedef struct
{
   uint16_t seq, largo;
   uint8_t marca;
   uint8_t datos[TAM_PAQ];
} Paq;

typedef struct
{
   uint32_t ts;
   uint64_t visto;
   int n;
   uint16_t paq[MAX_PAQ_CUADRO]; // indices al almacen, ordenados por numero de secuencia
} Cuadro;

struct Jitter
{
   JitterEventos ev;
   Paq *almacen;
   uint16_t libres[MAX_PAQ];
   int nLibres;
   Cuadro *cuadros[MAX_CUADROS]; // ordenados por marca de tiempo
   int nCuadros;
   Cuadro reserva[MAX_CUADROS];
   int usado[MAX_CUADROS];
   int tieneUltimo;
   uint32_t ultimoTs;
   // numero de secuencia del ultimo paquete del cuadro anterior: el siguiente cuadro tiene que empezar justo despues
   // (saltando paquetes de relleno), si no, se perdio un cuadro entero y no se puede entregar el que sigue
   int tieneFin;
   uint16_t finSeq;
   uint16_t relleno[MAX_RELLENO]; // numeros de secuencia de paquetes de solo relleno (anillo)
   int posRelleno, nRelleno;
   int esperandoClave, quiereClave;
   // estadisticas para el RTCP RR
   int tieneSeq;
   uint16_t maxSeq;
   uint32_t ciclos, baseSeq, recibidos, recibidosAntes, esperadosAntes;
   JitterEstad estad;
   uint8_t *au;
   // reenvios pedidos que no han llegado (en orden de secuencia) y la ida y vuelta medida con ellos
   Falta faltan[MAX_FALTAN];
   int nFaltan;
   uint32_t rttMs;
};

static int ts_mas_nuevo(uint32_t a, uint32_t b)
{
   uint32_t d = a - b;
   return d != 0 && d < (1u << 31);
}

Jitter *jitter_crear(const JitterEventos *ev)
{
   Jitter *j = calloc(1, sizeof(*j));
   if (!j) {
      return NULL;
   }
   j->almacen = malloc(sizeof(Paq) * MAX_PAQ);
   j->au = malloc(AU_MAX);
   if (!j->almacen || !j->au) {
      jitter_destruir(j);
      return NULL;
   }
   j->ev = *ev;
   for (int i = 0; i < MAX_PAQ; i++) {
      j->libres[i] = (uint16_t)(MAX_PAQ - 1 - i);
   }
   j->nLibres = MAX_PAQ;
   j->esperandoClave = 1;
   j->rttMs = 50;
   return j;
}

void jitter_destruir(Jitter *j)
{
   if (!j) {
      return;
   }
   free(j->almacen);
   free(j->au);
   free(j);
}

static void soltar_cuadro(Jitter *j, int k)
{
   Cuadro *c = j->cuadros[k];
   for (int i = 0; i < c->n; i++) {
      j->libres[j->nLibres++] = c->paq[i];
   }
   j->usado[c - j->reserva] = 0;
   memmove(j->cuadros + k, j->cuadros + k + 1, (size_t)(j->nCuadros - k - 1) * sizeof(j->cuadros[0]));
   j->nCuadros--;
}

void jitter_reiniciar(Jitter *j)
{
   while (j->nCuadros) {
      soltar_cuadro(j, 0);
   }
   j->tieneUltimo = 0;
   j->tieneFin = 0;
   j->esperandoClave = 1;
   j->quiereClave = 1;
   j->nFaltan = 0;
}

static int es_relleno(const Jitter *j, uint16_t seq)
{
   for (int i = 0; i < j->nRelleno; i++) {
      if (j->relleno[i] == seq) {
         return 1;
      }
   }
   return 0;
}

// El primer paquete de un cuadro debe seguir al ultimo del cuadro anterior (o a sus paquetes de relleno).
static int sigue_al_anterior(const Jitter *j, uint16_t primero)
{
   if (!j->tieneFin) {
      return 1; // al empezar o despues de tirar un cuadro sin final: se confia en es_cabeza y en esperar un IDR
   }
   uint16_t s = (uint16_t)(j->finSeq + 1);
   for (int i = 0; i <= MAX_RELLENO && s != primero; i++, s++) {
      if (!es_relleno(j, s)) {
         return 0;
      }
   }
   return s == primero;
}

static void falta_agregar(Jitter *j, uint16_t seq, uint64_t ahora)
{
   if (j->nFaltan == MAX_FALTAN) {
      memmove(j->faltan, j->faltan + 1, (MAX_FALTAN - 1) * sizeof(j->faltan[0]));
      j->nFaltan--;
   }
   Falta *f = &j->faltan[j->nFaltan++];
   f->seq = seq;
   f->intentos = 1;
   f->primero = f->ultimo = ahora;
}

// Llego un paquete: si era uno pedido, deja de pedirse (y si llego al primer pedido, mide la ida y vuelta).
static void falta_llego(Jitter *j, uint16_t seq, uint64_t ahora)
{
   for (int i = 0; i < j->nFaltan; i++) {
      if (j->faltan[i].seq == seq) {
         if (j->faltan[i].intentos == 1) {
            uint32_t m = (uint32_t)(ahora - j->faltan[i].primero);
            j->rttMs = (j->rttMs * 7 + m) / 8;
         }
         memmove(j->faltan + i, j->faltan + i + 1, (size_t)(j->nFaltan - i - 1) * sizeof(j->faltan[0]));
         j->nFaltan--;
         j->estad.recuperados++;
         return;
      }
   }
}

// Vuelve a pedir lo que sigue faltando despues de una ida y vuelta y media, juntando los numeros cercanos en un
// solo NACK (PID + mascara de los 16 siguientes); olvida lo que ya no llegaria a tiempo.
static void falta_reintentar(Jitter *j, uint64_t ahora)
{
   uint32_t espera = j->rttMs * 3 / 2;
   espera = espera < 30 ? 30 : espera > 120 ? 120 : espera;
   int k = 0;
   for (int i = 0; i < j->nFaltan; i++) {
      if (ahora - j->faltan[i].primero <= ESPERA_MS) {
         j->faltan[k++] = j->faltan[i];
      }
   }
   j->nFaltan = k;
   int activo = 0;
   uint16_t pid = 0, blp = 0;
   for (int i = 0; i < j->nFaltan; i++) {
      Falta *f = &j->faltan[i];
      if (f->intentos >= MAX_INTENTOS || ahora - f->ultimo < espera) {
         continue;
      }
      f->intentos++;
      f->ultimo = ahora;
      j->estad.reintentos++;
      uint16_t d = (uint16_t)(f->seq - pid);
      if (activo && d >= 1 && d <= 16) {
         blp |= (uint16_t)(1u << (d - 1));
         continue;
      }
      if (activo) {
         j->ev.nack(j->ev.ud, pid, blp);
         j->estad.nacks++;
      }
      activo = 1;
      pid = f->seq;
      blp = 0;
   }
   if (activo) {
      j->ev.nack(j->ev.ud, pid, blp);
      j->estad.nacks++;
   }
}

static Cuadro *cuadro_de(Jitter *j, uint32_t ts, uint64_t ahora)
{
   for (int i = 0; i < j->nCuadros; i++) {
      if (j->cuadros[i]->ts == ts) {
         return j->cuadros[i];
      }
   }
   if (j->tieneUltimo && !ts_mas_nuevo(ts, j->ultimoTs)) {
      return NULL; // un cuadro que ya se entrego o se tiro
   }
   if (j->nCuadros >= MAX_CUADROS) {
      return NULL;
   }
   int r = 0;
   while (j->usado[r]) {
      r++;
   }
   j->usado[r] = 1;
   Cuadro *c = &j->reserva[r];
   c->ts = ts;
   c->visto = ahora;
   c->n = 0;
   int k = 0;
   while (k < j->nCuadros && ts_mas_nuevo(ts, j->cuadros[k]->ts)) {
      k++;
   }
   memmove(j->cuadros + k + 1, j->cuadros + k, (size_t)(j->nCuadros - k) * sizeof(j->cuadros[0]));
   j->cuadros[k] = c;
   j->nCuadros++;
   return c;
}

static int es_cabeza(const uint8_t *p, int n)
{
   if (n < 1) {
      return 0;
   }
   int t = p[0] & 0x1F;
   if (t == 28) {
      return n > 1 && (p[1] & 0x80);
   }
   return t >= 1 && t <= 24;
}

static int poner(Jitter *j, int *n, const void *d, int m)
{
   if (*n + m > AU_MAX) {
      return -1;
   }
   memcpy(j->au + *n, d, (size_t)m);
   *n += m;
   return 0;
}

static int desempacar(Jitter *j, int *n, const uint8_t *p, int largo)
{
   static const uint8_t inicio[4] = {0, 0, 0, 1};
   int t = p[0] & 0x1F;
   if (t >= 1 && t <= 23) {
      return poner(j, n, inicio, 4) || poner(j, n, p, largo);
   }
   if (t == 24) { // STAP-A
      int i = 1;
      while (i + 2 <= largo) {
         int m = rd16(p + i);
         i += 2;
         if (!m || i + m > largo) {
            break;
         }
         if (poner(j, n, inicio, 4) || poner(j, n, p + i, m)) {
            return -1;
         }
         i += m;
      }
      return 0;
   }
   if (t == 28 && largo >= 2) { // FU-A
      if (p[1] & 0x80) {
         uint8_t cab = (uint8_t)((p[0] & 0xE0) | (p[1] & 0x1F));
         if (poner(j, n, inicio, 4) || poner(j, n, &cab, 1)) {
            return -1;
         }
      }
      return poner(j, n, p + 2, largo - 2);
   }
   return 0;
}

static int tiene_idr(const uint8_t *au, int n)
{
   for (int i = 0; i + 4 < n; i++) {
      if (au[i] == 0 && au[i + 1] == 0 && au[i + 2] == 0 && au[i + 3] == 1 && (au[i + 4] & 0x1F) == 5) {
         return 1;
      }
   }
   return 0;
}

// Arma la unidad de acceso si el cuadro esta completo: tiene la marca de fin, empieza en una cabeza de NAL justo
// despues del cuadro anterior y sus numeros de secuencia son seguidos. Devuelve el largo o -1.
static int armar(Jitter *j, const Cuadro *c)
{
   if (c->n == 0) {
      return -1;
   }
   const Paq *ultimo = &j->almacen[c->paq[c->n - 1]];
   if (!ultimo->marca) {
      return -1;
   }
   const Paq *primero = &j->almacen[c->paq[0]];
   if (!es_cabeza(primero->datos, primero->largo) || !sigue_al_anterior(j, primero->seq)) {
      return -1;
   }
   for (int i = 1; i < c->n; i++) {
      if (j->almacen[c->paq[i]].seq != (uint16_t)(j->almacen[c->paq[i - 1]].seq + 1)) {
         return -1;
      }
   }
   int n = 0;
   for (int i = 0; i < c->n; i++) {
      const Paq *pk = &j->almacen[c->paq[i]];
      if (desempacar(j, &n, pk->datos, pk->largo) < 0) {
         return -1;
      }
   }
   return n;
}

static void drenar(Jitter *j, uint64_t ahora)
{
   while (j->nCuadros) {
      Cuadro *c = j->cuadros[0];
      int n = armar(j, c);
      if (n > 0) {
         uint32_t ts = c->ts;
         j->ultimoTs = ts;
         j->tieneUltimo = 1;
         j->finSeq = j->almacen[c->paq[c->n - 1]].seq;
         j->tieneFin = 1;
         soltar_cuadro(j, 0);
         int clave = tiene_idr(j->au, n);
         if (j->esperandoClave) {
            if (!clave) {
               j->quiereClave = 1;
               j->estad.resincronias++;
               continue;
            }
            j->esperandoClave = 0;
         }
         j->estad.cuadros++;
         j->estad.ultimoTam = (uint32_t)n;
         j->ev.cuadro(j->ev.ud, j->au, n, clave, ts);
         continue;
      }
      if (ahora - c->visto > ESPERA_MS) {
         // se perdio un paquete (o un cuadro entero antes de este) y no llego el reenvio: se tira y se espera el
         // siguiente IDR. Si se sabe donde termina, el que sigue debe empezar despues de el.
         if (c->n) {
            const Paq *ultimo = &j->almacen[c->paq[c->n - 1]];
            j->tieneFin = ultimo->marca;
            j->finSeq = ultimo->seq;
         } else {
            j->tieneFin = 0;
         }
         j->ultimoTs = c->ts;
         j->tieneUltimo = 1;
         soltar_cuadro(j, 0);
         j->esperandoClave = 1;
         j->quiereClave = 1;
         j->estad.tirados++;
         continue;
      }
      break;
   }
}

void jitter_rtp(Jitter *j, const uint8_t *rtp, int n, uint64_t ahora)
{
   if (n < 12) {
      return;
   }
   int marca = (rtp[1] & 0x80) != 0;
   uint16_t seq = rd16(rtp + 2);
   uint32_t ts = rd32(rtp + 4);
   int h = 12 + 4 * (rtp[0] & 0x0F);
   if (n < h) {
      return;
   }
   if (rtp[0] & 0x10) {
      if (n < h + 4) {
         return;
      }
      h += 4 + 4 * rd16(rtp + h + 2);
      if (n < h) {
         return;
      }
   }
   int largo = n - h;
   if ((rtp[0] & 0x20) && largo > 0) { // relleno (paquetes de sondeo de ancho de banda)
      int rell = rtp[n - 1];
      largo = rell <= largo ? largo - rell : 0;
   }
   const uint8_t *carga = rtp + h;
   j->estad.paquetes++;

   // seguimiento de la secuencia: NACK de los huecos y numeros para el RR
   if (!j->tieneSeq) {
      j->tieneSeq = 1;
      j->baseSeq = j->maxSeq = seq;
      j->ciclos = j->recibidos = 0;
   }
   j->recibidos++;
   uint16_t delta = (uint16_t)(seq - j->maxSeq);
   if (delta >= 0x8000 && j->nFaltan) {
      falta_llego(j, seq, ahora); // atrasado: un reenvio o un paquete desordenado
   }
   if (delta != 0 && delta < 0x8000) {
      if (seq < j->maxSeq) {
         j->ciclos += 0x10000;
      }
      uint16_t hueco = (uint16_t)(delta - 1);
      if (hueco > 0 && hueco <= 255) {
         for (uint16_t q = (uint16_t)(j->maxSeq + 1); q != seq; q++) {
            falta_agregar(j, q, ahora);
         }
         uint16_t pid = (uint16_t)(j->maxSeq + 1);
         while (pid != seq) {
            uint16_t blp = 0, sig = (uint16_t)(pid + 1);
            for (int b = 0; b < 16 && sig != seq; b++, sig++) {
               blp |= (uint16_t)(1u << b);
            }
            j->ev.nack(j->ev.ud, pid, blp);
            j->estad.nacks++;
            pid = sig;
         }
      }
      j->maxSeq = seq;
   }

   if (largo <= 0) {
      // solo relleno (sondeo de ancho de banda): ocupa un numero de secuencia entre dos cuadros
      j->relleno[j->posRelleno] = seq;
      j->posRelleno = (j->posRelleno + 1) % MAX_RELLENO;
      if (j->nRelleno < MAX_RELLENO) {
         j->nRelleno++;
      }
      j->estad.relleno++;
      drenar(j, ahora);
      return;
   }
   if (largo > TAM_PAQ) {
      return;
   }
   Cuadro *c = cuadro_de(j, ts, ahora);
   if (!c) {
      return;
   }
   int k = c->n;
   for (int i = 0; i < c->n; i++) {
      int16_t d = (int16_t)(seq - j->almacen[c->paq[i]].seq);
      if (d == 0) {
         return; // repetido (reenvio de algo que ya teniamos)
      }
      if (d < 0) {
         k = i;
         break;
      }
   }
   if (j->nLibres == 0 || c->n >= MAX_PAQ_CUADRO) {
      j->estad.sinLugar++;
      jitter_reiniciar(j);
      return;
   }
   uint16_t idx = j->libres[--j->nLibres];
   Paq *pk = &j->almacen[idx];
   pk->seq = seq;
   pk->marca = (uint8_t)marca;
   pk->largo = (uint16_t)largo;
   memcpy(pk->datos, carga, (size_t)largo);
   memmove(c->paq + k + 1, c->paq + k, (size_t)(c->n - k) * sizeof(c->paq[0]));
   c->paq[k] = idx;
   c->n++;
   drenar(j, ahora);
}

void jitter_tiempo(Jitter *j, uint64_t ahora)
{
   if (j->nFaltan) {
      falta_reintentar(j, ahora);
   }
   drenar(j, ahora);
}

uint32_t jitter_rtt(const Jitter *j)
{
   return j->rttMs;
}

int jitter_quiere_clave(Jitter *j)
{
   int q = j->quiereClave;
   j->quiereClave = 0;
   return q;
}

int jitter_esperando_clave(const Jitter *j)
{
   return j->esperandoClave;
}

int jitter_reporte(Jitter *j, uint8_t *fraccion, uint32_t *perdidos, uint32_t *maxExt)
{
   if (!j->tieneSeq) {
      return 0;
   }
   uint32_t ext = j->ciclos + j->maxSeq;
   uint32_t esperados = ext - j->baseSeq + 1;
   uint32_t perd = esperados > j->recibidos ? esperados - j->recibidos : 0;
   uint32_t expIv = esperados - j->esperadosAntes;
   uint32_t rcvIv = j->recibidos - j->recibidosAntes;
   j->esperadosAntes = esperados;
   j->recibidosAntes = j->recibidos;
   uint32_t perdIv = expIv > rcvIv ? expIv - rcvIv : 0;
   *fraccion = (expIv == 0 || perdIv == 0) ? 0 : (uint8_t)((perdIv << 8) / expIv);
   *perdidos = perd & 0x00FFFFFF;
   *maxExt = ext;
   return 1;
}

void jitter_estad(const Jitter *j, JitterEstad *e)
{
   *e = j->estad;
}
