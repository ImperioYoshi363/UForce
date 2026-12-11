#include "ws.h"

#include "red.h"
#include "rtc/bytes.h"
#include "rtc/dtls.h" // rtc_azar

#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <curl/curl.h>
#include <mbedtls/base64.h>
#include <mbedtls/sha1.h>
#include <whb/log.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MENSAJE_MAX (512 * 1024) // la oferta SDP son ~5 KB; esto es solo un tope contra basura
#define GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

struct Ws
{
   CURL *c;
   uint8_t *rx; // bytes recibidos que aun no forman un cuadro completo
   size_t nrx, caprx;
   uint8_t *msg; // el mensaje que se esta juntando (puede venir en varios cuadros)
   size_t nmsg, capmsg;
   int tipoMsg;   // 1 texto, 2 binario, 0 ninguno
   int entregado; // el mensaje de msg ya se entrego: se descarta en la siguiente llamada
   int cerrado;
   char motivo[160];
};

static uint64_t ahora_ms(void)
{
   return (uint64_t)OSTicksToMilliseconds(OSGetTime());
}

static void dormir_ms(int ms)
{
   OSSleepTicks(OSMillisecondsToTicks(ms));
}

static int crecer(uint8_t **b, size_t *cap, size_t necesita)
{
   if (necesita <= *cap) {
      return 0;
   }
   size_t nuevo = *cap ? *cap : 16384;
   while (nuevo < necesita) {
      nuevo *= 2;
   }
   uint8_t *p = realloc(*b, nuevo);
   if (!p) {
      return -1;
   }
   *b = p;
   *cap = nuevo;
   return 0;
}

static int mandar_todo(Ws *w, const uint8_t *d, size_t n)
{
   uint64_t fin = ahora_ms() + 10000;
   while (n > 0) {
      size_t env = 0;
      CURLcode r = curl_easy_send(w->c, d, n, &env);
      if (r == CURLE_AGAIN) {
         if (ahora_ms() > fin) {
            snprintf(w->motivo, sizeof(w->motivo), "no se pudo mandar en 10 s");
            w->cerrado = 1;
            return -1;
         }
         dormir_ms(2);
         continue;
      }
      if (r != CURLE_OK) {
         snprintf(w->motivo, sizeof(w->motivo), "no se pudo mandar: %s", curl_easy_strerror(r));
         w->cerrado = 1;
         return -1;
      }
      d += env;
      n -= env;
   }
   return 0;
}

// Lee todo lo que ya llego, sin esperar. 1 si llego algo, 0 si nada, -1 si se cerro o fallo. Si llego algo y luego
// el cierre, da 1 (y queda cerrado): lo ultimo que mando el servidor antes de cerrar tambien se lee.
static int leer(Ws *w)
{
   int algo = 0;
   for (;;) {
      if (crecer(&w->rx, &w->caprx, w->nrx + 16384) < 0 || w->nrx > 2 * MENSAJE_MAX) {
         snprintf(w->motivo, sizeof(w->motivo), "llegaron demasiados datos");
         w->cerrado = 1;
         return -1;
      }
      size_t n = 0;
      CURLcode r = curl_easy_recv(w->c, w->rx + w->nrx, w->caprx - w->nrx, &n);
      if (r == CURLE_AGAIN) {
         return algo;
      }
      if (r != CURLE_OK) {
         snprintf(w->motivo, sizeof(w->motivo), "error al recibir: %s", curl_easy_strerror(r));
         w->cerrado = 1;
         return algo ? 1 : -1;
      }
      if (n == 0) {
         snprintf(w->motivo, sizeof(w->motivo), "el servidor cerró la conexión");
         w->cerrado = 1;
         return algo ? 1 : -1;
      }
      w->nrx += n;
      algo = 1;
   }
}

static int mandar_cuadro(Ws *w, int op, const uint8_t *d, size_t n)
{
   if (w->cerrado) {
      return -1;
   }
   uint8_t h[14];
   size_t k = 0;
   h[k++] = (uint8_t)(0x80 | op);
   if (n < 126) {
      h[k++] = (uint8_t)(0x80 | n);
   } else if (n < 65536) {
      h[k++] = 0x80 | 126;
      wr16(h + k, (uint16_t)n);
      k += 2;
   } else {
      h[k++] = 0x80 | 127;
      wr32(h + k, 0);
      wr32(h + k + 4, (uint32_t)n);
      k += 8;
   }
   uint8_t mascara[4];
   rtc_azar(mascara, sizeof(mascara)); // el cliente siempre enmascara (RFC 6455 5.3)
   memcpy(h + k, mascara, 4);
   k += 4;
   uint8_t *b = malloc(k + n);
   if (!b) {
      return -1;
   }
   memcpy(b, h, k);
   for (size_t i = 0; i < n; i++) {
      b[k + i] = d[i] ^ mascara[i & 3];
   }
   int r = mandar_todo(w, b, k + n);
   free(b);
   return r;
}

int ws_mandar_texto(Ws *w, const char *texto)
{
   return w ? mandar_cuadro(w, 1, (const uint8_t *)texto, strlen(texto)) : -1;
}

// Un cuadro completo al principio de rx: 1 (y lo que trae, ya sin mascara), 0 si falta, -1 si no sirve.
static int cuadro(Ws *w, int *op, int *fin, uint8_t **carga, size_t *n, size_t *total)
{
   if (w->nrx < 2) {
      return 0;
   }
   uint8_t *b = w->rx;
   size_t h = 2;
   uint64_t largo = b[1] & 0x7F;
   if (largo == 126) {
      if (w->nrx < 4) {
         return 0;
      }
      largo = rd16(b + 2);
      h = 4;
   } else if (largo == 127) {
      if (w->nrx < 10) {
         return 0;
      }
      largo = ((uint64_t)rd32(b + 2) << 32) | rd32(b + 6);
      h = 10;
   }
   int enmascarado = (b[1] & 0x80) != 0;
   if (enmascarado) {
      h += 4;
   }
   if (largo > MENSAJE_MAX) {
      snprintf(w->motivo, sizeof(w->motivo), "un cuadro de %llu bytes", (unsigned long long)largo);
      w->cerrado = 1;
      return -1;
   }
   if (w->nrx < h + largo) {
      return 0;
   }
   if (enmascarado) {
      const uint8_t *m = b + h - 4;
      for (size_t i = 0; i < largo; i++) {
         b[h + i] ^= m[i & 3];
      }
   }
   *op = b[0] & 0x0F;
   *fin = (b[0] & 0x80) != 0;
   *carga = b + h;
   *n = (size_t)largo;
   *total = h + (size_t)largo;
   return 1;
}

// 1 = mensaje completo en msg, 0 = sigue, -1 = se cerro.
static int procesar(Ws *w, int op, int fin, const uint8_t *d, size_t n)
{
   switch (op) {
   case 8: {
      int codigo = n >= 2 ? rd16(d) : 0;
      snprintf(w->motivo, sizeof(w->motivo), "el servidor cerró la señalización (código %d%s%.*s)", codigo,
               n > 2 ? ": " : "", n > 2 ? (int)(n - 2 > 80 ? 80 : n - 2) : 0, n > 2 ? (const char *)d + 2 : "");
      mandar_cuadro(w, 8, d, n >= 2 ? 2 : 0);
      w->cerrado = 1;
      return -1;
   }
   case 9:
      mandar_cuadro(w, 10, d, n);
      return 0;
   case 1:
   case 2:
      w->tipoMsg = op;
      w->nmsg = 0;
      break;
   case 0:
      if (!w->tipoMsg) {
         return 0;
      }
      break;
   default:
      return 0; // pong u otro
   }
   if (w->nmsg + n > MENSAJE_MAX || crecer(&w->msg, &w->capmsg, w->nmsg + n + 1) < 0) {
      snprintf(w->motivo, sizeof(w->motivo), "un mensaje demasiado grande");
      w->cerrado = 1;
      return -1;
   }
   memcpy(w->msg + w->nmsg, d, n);
   w->nmsg += n;
   w->msg[w->nmsg] = 0;
   return fin ? 1 : 0;
}

int ws_recibir(Ws *w, int esperaMs, const char **msg, int *largo, int *binario)
{
   if (!w) {
      return -1;
   }
   if (w->entregado) {
      w->entregado = 0;
      w->nmsg = 0;
      w->tipoMsg = 0;
   }
   uint64_t fin = ahora_ms() + (uint64_t)(esperaMs > 0 ? esperaMs : 0);
   for (;;) {
      int op, ultimo, r;
      uint8_t *carga;
      size_t n, total;
      while ((r = cuadro(w, &op, &ultimo, &carga, &n, &total)) == 1) {
         int listo = procesar(w, op, ultimo, carga, n);
         memmove(w->rx, w->rx + total, w->nrx - total);
         w->nrx -= total;
         if (listo < 0) {
            return -1;
         }
         if (listo == 1) {
            *msg = (const char *)w->msg;
            *largo = (int)w->nmsg;
            *binario = w->tipoMsg == 2;
            w->entregado = 1;
            return 1;
         }
      }
      if (r < 0 || w->cerrado) {
         return -1;
      }
      int l = leer(w);
      if (l < 0) {
         return -1;
      }
      if (l > 0) {
         continue;
      }
      if (ahora_ms() >= fin) {
         return 0;
      }
      dormir_ms(5);
   }
}

const char *ws_motivo(const Ws *w)
{
   return w ? w->motivo : "";
}

static void base64(const uint8_t *d, size_t n, char *out, size_t max)
{
   size_t olen = 0;
   if (mbedtls_base64_encode((unsigned char *)out, max, &olen, d, n) != 0) {
      olen = 0;
   }
   out[olen < max ? olen : max - 1] = 0;
}

Ws *ws_abrir(const char *url, const char *const *cabeceras, char *error, int maxError)
{
   int seguro;
   const char *resto;
   if (strncmp(url, "wss://", 6) == 0) {
      seguro = 1;
      resto = url + 6;
   } else if (strncmp(url, "ws://", 5) == 0) {
      seguro = 0;
      resto = url + 5;
   } else {
      snprintf(error, (size_t)maxError, "dirección de WebSocket rara: %.60s", url);
      return NULL;
   }
   size_t lh = strcspn(resto, "/?");
   char host[256];
   snprintf(host, sizeof(host), "%.*s", (int)(lh < 255 ? lh : 255), resto);
   // el puerto de siempre no va en Host (como el navegador)
   size_t lhost = strlen(host);
   const char *puertoNormal = seguro ? ":443" : ":80";
   if (lhost > strlen(puertoNormal) && strcmp(host + lhost - strlen(puertoNormal), puertoNormal) == 0) {
      host[lhost - strlen(puertoNormal)] = 0;
   }
   const char *ruta = resto + lh;
   char curlUrl[300];
   snprintf(curlUrl, sizeof(curlUrl), "%s://%.*s/", seguro ? "https" : "http", (int)(lh < 255 ? lh : 255), resto);

   if (rtc_iniciar() < 0) {
      snprintf(error, (size_t)maxError, "sin generador aleatorio");
      return NULL;
   }
   Ws *w = calloc(1, sizeof(*w));
   if (!w) {
      snprintf(error, (size_t)maxError, "sin memoria");
      return NULL;
   }
   w->c = red_conexion(curlUrl, error, maxError);
   if (!w->c) {
      free(w);
      return NULL;
   }

   uint8_t azar[16];
   rtc_azar(azar, sizeof(azar));
   char clave[32];
   base64(azar, sizeof(azar), clave, sizeof(clave));
   size_t largo = 512 + strlen(ruta) + strlen(host);
   for (int i = 0; cabeceras && cabeceras[i]; i++) {
      largo += strlen(cabeceras[i]) + 2;
   }
   char *pet = malloc(largo);
   if (!pet) {
      snprintf(error, (size_t)maxError, "sin memoria");
      ws_cerrar(w);
      return NULL;
   }
   int k = snprintf(pet, largo,
                    "GET %s%s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                    "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n",
                    ruta[0] == '/' ? "" : "/", ruta, host, clave);
   for (int i = 0; cabeceras && cabeceras[i]; i++) {
      k += snprintf(pet + k, largo - (size_t)k, "%s\r\n", cabeceras[i]);
   }
   k += snprintf(pet + k, largo - (size_t)k, "\r\n");
   int r = mandar_todo(w, (const uint8_t *)pet, (size_t)k);
   free(pet);
   if (r < 0) {
      snprintf(error, (size_t)maxError, "%s", w->motivo);
      ws_cerrar(w);
      return NULL;
   }

   // la respuesta: hasta la linea vacia; lo que venga despues ya son cuadros
   uint64_t fin = ahora_ms() + 15000;
   char *cab = NULL;
   while (!cab) {
      int l = leer(w);
      if (l < 0) {
         snprintf(error, (size_t)maxError, "%s", w->motivo);
         ws_cerrar(w);
         return NULL;
      }
      if (w->nrx >= 4) {
         for (size_t i = 0; i + 3 < w->nrx; i++) {
            if (memcmp(w->rx + i, "\r\n\r\n", 4) == 0) {
               cab = malloc(i + 3);
               if (cab) {
                  memcpy(cab, w->rx, i + 2);
                  cab[i + 2] = 0;
               }
               memmove(w->rx, w->rx + i + 4, w->nrx - i - 4);
               w->nrx -= i + 4;
               break;
            }
         }
         if (!cab && w->nrx > 16384) {
            break;
         }
      }
      if (!cab) {
         if (ahora_ms() > fin) {
            break;
         }
         dormir_ms(5);
      }
   }
   if (!cab) {
      snprintf(error, (size_t)maxError, "el servidor no contestó el saludo del WebSocket");
      ws_cerrar(w);
      return NULL;
   }
   // "HTTP/1.1 101 Switching Protocols"
   const char *sp = strchr(cab, ' ');
   if (!sp || atoi(sp + 1) != 101) {
      snprintf(error, (size_t)maxError, "el servidor no aceptó el WebSocket: %.*s", (int)strcspn(cab, "\r\n"), cab);
      free(cab);
      ws_cerrar(w);
      return NULL;
   }
   char esperado[64], base[80];
   snprintf(base, sizeof(base), "%s%s", clave, GUID);
   uint8_t sha[20];
   mbedtls_sha1_ret((const unsigned char *)base, strlen(base), sha);
   base64(sha, sizeof(sha), esperado, sizeof(esperado));
   int aceptado = 0;
   for (char *l = cab; l && *l;) {
      char *fl = strstr(l, "\r\n");
      if (fl) {
         *fl = 0;
      }
      if (strncasecmp(l, "Sec-WebSocket-Accept:", 21) == 0) {
         const char *v = l + 21;
         while (*v == ' ') {
            v++;
         }
         aceptado = strncmp(v, esperado, strlen(esperado)) == 0;
      }
      l = fl ? fl + 2 : NULL;
   }
   free(cab);
   if (!aceptado) {
      snprintf(error, (size_t)maxError, "Sec-WebSocket-Accept no coincide");
      ws_cerrar(w);
      return NULL;
   }
   WHBLogPrintf("ws: abierto (%s)", seguro ? "TLS" : "sin TLS");
   return w;
}

void ws_cerrar(Ws *w)
{
   if (!w) {
      return;
   }
   if (!w->cerrado && w->c) {
      uint8_t codigo[2];
      wr16(codigo, 1000);
      mandar_cuadro(w, 8, codigo, 2);
   }
   red_conexion_cerrar(w->c);
   free(w->rx);
   free(w->msg);
   free(w);
}
