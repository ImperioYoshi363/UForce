#include "json.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PROFUNDIDAD_MAX 64

typedef struct
{
   const char *p;
   int prof;
} Lector;

static void espacios(Lector *l)
{
   while (*l->p == ' ' || *l->p == '\t' || *l->p == '\n' || *l->p == '\r') {
      l->p++;
   }
}

static int hex4(const char *p, unsigned *v)
{
   unsigned r = 0;
   for (int i = 0; i < 4; i++) {
      char c = p[i];
      r <<= 4;
      if (c >= '0' && c <= '9') {
         r |= (unsigned)(c - '0');
      } else if (c >= 'a' && c <= 'f') {
         r |= (unsigned)(c - 'a' + 10);
      } else if (c >= 'A' && c <= 'F') {
         r |= (unsigned)(c - 'A' + 10);
      } else {
         return 0;
      }
   }
   *v = r;
   return 1;
}

static char *utf8_pon(char *d, unsigned cp)
{
   if (cp < 0x80) {
      *d++ = (char)cp;
   } else if (cp < 0x800) {
      *d++ = (char)(0xC0 | (cp >> 6));
      *d++ = (char)(0x80 | (cp & 0x3F));
   } else if (cp < 0x10000) {
      *d++ = (char)(0xE0 | (cp >> 12));
      *d++ = (char)(0x80 | ((cp >> 6) & 0x3F));
      *d++ = (char)(0x80 | (cp & 0x3F));
   } else {
      *d++ = (char)(0xF0 | (cp >> 18));
      *d++ = (char)(0x80 | ((cp >> 12) & 0x3F));
      *d++ = (char)(0x80 | ((cp >> 6) & 0x3F));
      *d++ = (char)(0x80 | (cp & 0x3F));
   }
   return d;
}

// l->p apunta a la comilla de apertura. El texto decodificado nunca es mas largo que el escrito.
static char *leer_cadena(Lector *l)
{
   if (*l->p != '"') {
      return NULL;
   }
   const char *s = ++l->p;
   const char *e = s;
   while (*e && *e != '"') {
      if (*e == '\\') {
         e++;
         if (!*e) {
            return NULL;
         }
      }
      e++;
   }
   if (*e != '"') {
      return NULL;
   }
   char *out = malloc((size_t)(e - s) + 1);
   if (!out) {
      return NULL;
   }
   char *d = out;
   const char *p = s;
   while (p < e) {
      char c = *p++;
      if (c != '\\') {
         *d++ = c;
         continue;
      }
      c = *p++;
      switch (c) {
      case '"': *d++ = '"'; break;
      case '\\': *d++ = '\\'; break;
      case '/': *d++ = '/'; break;
      case 'b': *d++ = '\b'; break;
      case 'f': *d++ = '\f'; break;
      case 'n': *d++ = '\n'; break;
      case 'r': *d++ = '\r'; break;
      case 't': *d++ = '\t'; break;
      case 'u': {
         unsigned cp;
         if (e - p < 4 || !hex4(p, &cp)) {
            free(out);
            return NULL;
         }
         p += 4;
         // par sustituto UTF-16 (emoji y similares)
         if (cp >= 0xD800 && cp <= 0xDBFF && e - p >= 6 && p[0] == '\\' && p[1] == 'u') {
            unsigned bajo;
            if (hex4(p + 2, &bajo) && bajo >= 0xDC00 && bajo <= 0xDFFF) {
               cp = 0x10000 + ((cp - 0xD800) << 10) + (bajo - 0xDC00);
               p += 6;
            }
         }
         d = utf8_pon(d, cp);
         break;
      }
      default:
         free(out);
         return NULL;
      }
   }
   *d = 0;
   l->p = e + 1;
   return out;
}

static Json *nuevo(JsonTipo t)
{
   Json *j = calloc(1, sizeof(Json));
   if (j) {
      j->tipo = t;
   }
   return j;
}

static int palabra(Lector *l, const char *w)
{
   size_t n = strlen(w);
   if (strncmp(l->p, w, n) == 0) {
      l->p += n;
      return 1;
   }
   return 0;
}

static Json *leer_valor(Lector *l)
{
   espacios(l);
   char c = *l->p;
   if (c == '{' || c == '[') {
      if (++l->prof > PROFUNDIDAD_MAX) {
         return NULL;
      }
      int obj = c == '{';
      char cierre = obj ? '}' : ']';
      Json *j = nuevo(obj ? JSON_OBJETO : JSON_LISTA);
      if (!j) {
         return NULL;
      }
      l->p++;
      Json **cola = &j->hijo;
      espacios(l);
      if (*l->p == cierre) {
         l->p++;
         l->prof--;
         return j;
      }
      for (;;) {
         char *clave = NULL;
         if (obj) {
            espacios(l);
            clave = leer_cadena(l);
            if (!clave) {
               goto mal;
            }
            espacios(l);
            if (*l->p != ':') {
               free(clave);
               goto mal;
            }
            l->p++;
         }
         Json *v = leer_valor(l);
         if (!v) {
            free(clave);
            goto mal;
         }
         v->clave = clave;
         *cola = v;
         cola = &v->sig;
         espacios(l);
         if (*l->p == ',') {
            l->p++;
            continue;
         }
         if (*l->p == cierre) {
            l->p++;
            break;
         }
         goto mal;
      }
      l->prof--;
      return j;
   mal:
      json_liberar(j);
      return NULL;
   }
   if (c == '"') {
      Json *j = nuevo(JSON_TEXTO);
      if (!j) {
         return NULL;
      }
      j->texto = leer_cadena(l);
      if (!j->texto) {
         free(j);
         return NULL;
      }
      return j;
   }
   if (palabra(l, "true") || palabra(l, "false")) {
      Json *j = nuevo(JSON_BOOL);
      if (j) {
         j->numero = l->p[-1] == 'e' && l->p[-2] == 'u' ? 1.0 : 0.0;
      }
      return j;
   }
   if (palabra(l, "null")) {
      return nuevo(JSON_NULO);
   }
   if (c == '-' || (c >= '0' && c <= '9')) {
      char *fin = NULL;
      double v = strtod(l->p, &fin);
      if (!fin || fin == l->p) {
         return NULL;
      }
      l->p = fin;
      Json *j = nuevo(JSON_NUMERO);
      if (j) {
         j->numero = v;
      }
      return j;
   }
   return NULL;
}

Json *json_leer(const char *texto)
{
   if (!texto) {
      return NULL;
   }
   Lector l = {texto, 0};
   // marca de orden de bytes UTF-8, por si acaso
   if ((uint8_t)l.p[0] == 0xEF && (uint8_t)l.p[1] == 0xBB && (uint8_t)l.p[2] == 0xBF) {
      l.p += 3;
   }
   Json *j = leer_valor(&l);
   if (!j) {
      return NULL;
   }
   espacios(&l);
   if (*l.p) {
      json_liberar(j);
      return NULL;
   }
   return j;
}

void json_liberar(Json *j)
{
   while (j) {
      Json *sig = j->sig;
      json_liberar(j->hijo);
      free(j->clave);
      free(j->texto);
      free(j);
      j = sig;
   }
}

Json *json_campo(const Json *obj, const char *clave)
{
   if (!obj || obj->tipo != JSON_OBJETO) {
      return NULL;
   }
   for (Json *h = obj->hijo; h; h = h->sig) {
      if (h->clave && strcmp(h->clave, clave) == 0) {
         return h;
      }
   }
   return NULL;
}

Json *json_ruta(const Json *j, const char *ruta)
{
   char parte[64];
   const Json *actual = j;
   while (actual && *ruta) {
      const char *punto = strchr(ruta, '.');
      size_t n = punto ? (size_t)(punto - ruta) : strlen(ruta);
      if (n >= sizeof(parte)) {
         return NULL;
      }
      memcpy(parte, ruta, n);
      parte[n] = 0;
      actual = json_campo(actual, parte);
      ruta += n + (punto ? 1 : 0);
   }
   return (Json *)actual;
}

const char *json_texto(const Json *obj, const char *clave)
{
   Json *c = json_campo(obj, clave);
   return c && c->tipo == JSON_TEXTO ? c->texto : NULL;
}

double json_numero(const Json *obj, const char *clave, double siFalta)
{
   Json *c = json_campo(obj, clave);
   if (!c) {
      return siFalta;
   }
   if (c->tipo == JSON_NUMERO || c->tipo == JSON_BOOL) {
      return c->numero;
   }
   if (c->tipo == JSON_TEXTO && c->texto) {
      char *fin = NULL;
      double v = strtod(c->texto, &fin);
      if (fin && fin != c->texto) {
         return v;
      }
   }
   return siFalta;
}

int json_verdad(const Json *obj, const char *clave)
{
   Json *c = json_campo(obj, clave);
   return c && c->tipo == JSON_BOOL && c->numero != 0.0;
}

int json_cuantos(const Json *lista)
{
   if (!lista || (lista->tipo != JSON_LISTA && lista->tipo != JSON_OBJETO)) {
      return 0;
   }
   int n = 0;
   for (Json *h = lista->hijo; h; h = h->sig) {
      n++;
   }
   return n;
}

Json *json_elemento(const Json *lista, int i)
{
   if (!lista || (lista->tipo != JSON_LISTA && lista->tipo != JSON_OBJETO)) {
      return NULL;
   }
   for (Json *h = lista->hijo; h; h = h->sig) {
      if (i-- == 0) {
         return h;
      }
   }
   return NULL;
}

size_t json_escapar(char *dst, size_t n, const char *s)
{
   static const char hex[] = "0123456789abcdef";
   size_t k = 0;
#define PON(c)                                                                                                  \
   do {                                                                                                         \
      if (k + 1 < n) {                                                                                          \
         dst[k] = (c);                                                                                          \
      }                                                                                                         \
      k++;                                                                                                      \
   } while (0)
   PON('"');
   for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
      unsigned char c = *p;
      if (c == '"' || c == '\\') {
         PON('\\');
         PON((char)c);
      } else if (c == '\n') {
         PON('\\');
         PON('n');
      } else if (c == '\r') {
         PON('\\');
         PON('r');
      } else if (c == '\t') {
         PON('\\');
         PON('t');
      } else if (c < 0x20) {
         PON('\\');
         PON('u');
         PON('0');
         PON('0');
         PON(hex[c >> 4]);
         PON(hex[c & 15]);
      } else {
         PON((char)c);
      }
   }
   PON('"');
#undef PON
   if (n) {
      dst[k < n ? k : n - 1] = 0;
   }
   return k;
}
