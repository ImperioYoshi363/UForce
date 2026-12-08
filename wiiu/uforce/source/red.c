#include "red.h"

#include "certificados.h"
#include "idioma.h"

#include <coreinit/time.h>
#include <curl/curl.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <whb/log.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define RESPUESTA_MAX (16 * 1024 * 1024)

// time() de wut es la hora LOCAL de la consola tomada como si fuera UTC (en Mexico, 6 h atras). Para que un
// certificado recien emitido no falle por eso, se aceptan los que empiezan a valer hasta 36 h "en el futuro".
#define TOLERANCIA_FUTURO_S (36 * 3600)

// GeForce NOW se habla como su cliente web (play.geforcenow.com), asi que por omision se dice Chrome; gfn.c manda
// otra en el inicio de sesion (la de la Steam Deck, como OpenNOW-Vita y Kasumi).
#define AGENTE RED_AGENTE

static CURL *sCurl[RED_CANALES]; // uno por hilo (curl no deja usar el mismo desde dos a la vez)
static volatile int sCancelado;
static int64_t sAdelanto; // el certificado "del futuro" mas lejano visto en la ultima conexion (segundos)

void red_fecha_consola(char *d, int n)
{
   static const char *meses[] = {"enero", "febrero", "marzo", "abril", "mayo", "junio", "julio",
                                 "agosto", "septiembre", "octubre", "noviembre", "diciembre"};
   OSCalendarTime ct;
   OSTicksToCalendarTime(OSGetTime(), &ct);
   snprintf(d, n, T("%d de %s de %d, %d:%02d"), (int)ct.tm_mday,
            T(meses[(ct.tm_mon >= 0 && ct.tm_mon < 12) ? ct.tm_mon : 0]), (int)ct.tm_year, (int)ct.tm_hour,
            (int)ct.tm_min);
}

// Dias desde 1970-01-01 (algoritmo days_from_civil de H. Hinnant).
static int64_t dias_desde_1970(int y, int m, int d)
{
   y -= m <= 2;
   int64_t era = (y >= 0 ? y : y - 399) / 400;
   int64_t yoe = y - era * 400;
   int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
   int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
   return era * 146097 + doe - 719468;
}

static int64_t segundos(const mbedtls_x509_time *t)
{
   return dias_desde_1970(t->year, t->mon, t->day) * 86400 + t->hour * 3600 + t->min * 60 + t->sec;
}

// mbedTLS llama esto por cada certificado de la cadena con lo que encontro mal en 'flags'.
static int verificar(void *ud, mbedtls_x509_crt *crt, int prof, uint32_t *flags)
{
   (void)ud;
   (void)prof;
   if (*flags & MBEDTLS_X509_BADCERT_FUTURE) {
      int64_t adelanto = segundos(&crt->valid_from) - (int64_t)time(NULL);
      if (adelanto <= TOLERANCIA_FUTURO_S) {
         *flags &= ~(uint32_t)MBEDTLS_X509_BADCERT_FUTURE;
      } else if (adelanto > sAdelanto) {
         sAdelanto = adelanto;
      }
   }
   return 0;
}

// curl deja tocar la configuracion de mbedTLS antes de cada conexion nueva.
static CURLcode preparar_tls(CURL *c, void *ssl_ctx, void *ud)
{
   (void)c;
   (void)ud;
   mbedtls_ssl_conf_verify((mbedtls_ssl_config *)ssl_ctx, verificar, NULL);
   return CURLE_OK;
}

int red_iniciar(void)
{
   CURLcode c = curl_global_init(CURL_GLOBAL_DEFAULT);
   if (c != CURLE_OK) {
      WHBLogPrintf("red: curl_global_init fallo (%d)", (int)c);
      return -1;
   }
   curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
   WHBLogPrintf("red: curl %s, %s", v ? v->version : "?", v && v->ssl_version ? v->ssl_version : "sin TLS");
   char fecha[64];
   red_fecha_consola(fecha, sizeof(fecha));
   time_t t = time(NULL);
   struct tm g;
   gmtime_r(&t, &g);
   WHBLogPrintf("reloj de la consola: %s (time() = %04d-%02d-%02d %02d:%02d)", fecha, g.tm_year + 1900, g.tm_mon + 1,
                g.tm_mday, g.tm_hour, g.tm_min);
   return 0;
}

void red_terminar(void)
{
   for (int i = 0; i < RED_CANALES; i++) {
      if (sCurl[i]) {
         curl_easy_cleanup(sCurl[i]);
         sCurl[i] = NULL;
      }
   }
   curl_global_cleanup();
}

void red_cancelar(void)
{
   sCancelado = 1;
}

static size_t escribir(char *ptr, size_t size, size_t nmemb, void *ud)
{
   RedRespuesta *r = ud;
   size_t n = size * nmemb;
   if (r->largo + n > RESPUESTA_MAX) {
      return 0;
   }
   char *nuevo = realloc(r->cuerpo, r->largo + n + 1);
   if (!nuevo) {
      return 0;
   }
   memcpy(nuevo + r->largo, ptr, n);
   r->largo += n;
   nuevo[r->largo] = 0;
   r->cuerpo = nuevo;
   return n;
}

static int progreso(void *ud, curl_off_t a, curl_off_t b, curl_off_t c, curl_off_t d)
{
   (void)ud;
   (void)a;
   (void)b;
   (void)c;
   (void)d;
   return sCancelado ? 1 : 0;
}

int red_pedir(const char *metodo, const char *url, const char *cuerpo, const char *tipo,
              const char *const *cabeceras, RedRespuesta *r)
{
   return red_pedir_en(RED_PRINCIPAL, metodo, url, cuerpo, tipo, cabeceras, r);
}

int red_pedir_en(int canal, const char *metodo, const char *url, const char *cuerpo, const char *tipo,
                 const char *const *cabeceras, RedRespuesta *r)
{
   memset(r, 0, sizeof(*r));
   if (sCancelado) {
      snprintf(r->error, sizeof(r->error), "cancelado");
      return -1;
   }
   if (canal < 0 || canal >= RED_CANALES) {
      canal = RED_PRINCIPAL;
   }
   if (!sCurl[canal]) {
      sCurl[canal] = curl_easy_init();
      if (!sCurl[canal]) {
         snprintf(r->error, sizeof(r->error), "curl_easy_init fallo");
         return -1;
      }
   }
   CURL *c = sCurl[canal];
   curl_easy_reset(c); // conserva las conexiones abiertas (y su TLS) para la siguiente peticion

   struct curl_slist *lista = NULL;
   char idiomaCab[64];
   const char *loc = idioma_locale();
   snprintf(idiomaCab, sizeof(idiomaCab), "Accept-Language: %s,%.2s;q=0.9", loc, loc);
   lista = curl_slist_append(lista, idiomaCab);
   char tipoCab[128];
   if (cuerpo && tipo) {
      snprintf(tipoCab, sizeof(tipoCab), "Content-Type: %s", tipo);
      lista = curl_slist_append(lista, tipoCab);
   }
   for (int i = 0; cabeceras && cabeceras[i]; i++) {
      lista = curl_slist_append(lista, cabeceras[i]);
   }

   struct curl_blob raices = {(void *)CERTIFICADOS_RAIZ, sizeof(CERTIFICADOS_RAIZ) - 1, CURL_BLOB_NOCOPY};
   char errbuf[CURL_ERROR_SIZE];
   errbuf[0] = 0;

   curl_easy_setopt(c, CURLOPT_URL, url);
   curl_easy_setopt(c, CURLOPT_USERAGENT, AGENTE);
   curl_easy_setopt(c, CURLOPT_HTTPHEADER, lista);
   curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, ""); // gzip / brotli: menos datos por el Wi-Fi
   curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &raices);
   curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
   curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
   static int avisado;
   if (curl_easy_setopt(c, CURLOPT_SSL_CTX_FUNCTION, preparar_tls) != CURLE_OK && !avisado) {
      avisado = 1;
      WHBLogPrint("red: este curl no deja ajustar mbedTLS (sin tolerancia de zona horaria)");
   }
   curl_easy_setopt(c, CURLOPT_IPRESOLVE, (long)CURL_IPRESOLVE_V4);
   curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
   curl_easy_setopt(c, CURLOPT_TIMEOUT, 45L);
   curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
   curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
   curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, escribir);
   curl_easy_setopt(c, CURLOPT_WRITEDATA, r);
   curl_easy_setopt(c, CURLOPT_NOPROGRESS, 0L);
   curl_easy_setopt(c, CURLOPT_XFERINFOFUNCTION, progreso);

   if (strcmp(metodo, "POST") == 0) {
      curl_easy_setopt(c, CURLOPT_POST, 1L);
      curl_easy_setopt(c, CURLOPT_POSTFIELDS, cuerpo ? cuerpo : "");
      curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)(cuerpo ? strlen(cuerpo) : 0));
   } else if (strcmp(metodo, "GET") == 0) {
      curl_easy_setopt(c, CURLOPT_HTTPGET, 1L);
   } else {
      curl_easy_setopt(c, CURLOPT_CUSTOMREQUEST, metodo);
      if (cuerpo) {
         curl_easy_setopt(c, CURLOPT_POSTFIELDS, cuerpo);
         curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)strlen(cuerpo));
      }
   }

   sAdelanto = 0;
   CURLcode res = curl_easy_perform(c);
   curl_slist_free_all(lista);
   curl_easy_setopt(c, CURLOPT_HTTPHEADER, NULL);
   curl_easy_setopt(c, CURLOPT_ERRORBUFFER, NULL);

   if (res != CURLE_OK) {
      snprintf(r->error, sizeof(r->error), "%s", errbuf[0] ? errbuf : curl_easy_strerror(res));
      if (strstr(r->error, "BADCERT_FUTURE")) {
         r->relojMal = 1;
         WHBLogPrintf("red: el certificado empieza a valer %lld h despues de la hora de la consola",
                      (long long)(sAdelanto / 3600));
      } else if (strstr(r->error, "BADCERT_EXPIRED")) {
         r->relojMal = 2;
      }
      // sin la direccion completa: puede llevar datos de la cuenta
      WHBLogPrintf("red: %s %.60s... fallo: %s", metodo, url, r->error);
      return -1;
   }
   curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &r->estado);
   return 0;
}

void *red_conexion(const char *url, char *error, int maxError)
{
   if (sCancelado) {
      snprintf(error, (size_t)maxError, "cancelado");
      return NULL;
   }
   CURL *c = curl_easy_init();
   if (!c) {
      snprintf(error, (size_t)maxError, "curl_easy_init fallo");
      return NULL;
   }
   struct curl_blob raices = {(void *)CERTIFICADOS_RAIZ, sizeof(CERTIFICADOS_RAIZ) - 1, CURL_BLOB_NOCOPY};
   char errbuf[CURL_ERROR_SIZE];
   errbuf[0] = 0;
   curl_easy_setopt(c, CURLOPT_URL, url);
   curl_easy_setopt(c, CURLOPT_CONNECT_ONLY, 1L);
   curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &raices);
   curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 1L);
   curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 2L);
   curl_easy_setopt(c, CURLOPT_SSL_CTX_FUNCTION, preparar_tls);
   curl_easy_setopt(c, CURLOPT_IPRESOLVE, (long)CURL_IPRESOLVE_V4);
   curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 15L);
   curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
   curl_easy_setopt(c, CURLOPT_ERRORBUFFER, errbuf);
   sAdelanto = 0;
   CURLcode res = curl_easy_perform(c);
   curl_easy_setopt(c, CURLOPT_ERRORBUFFER, NULL);
   if (res != CURLE_OK) {
      snprintf(error, (size_t)maxError, "%s", errbuf[0] ? errbuf : curl_easy_strerror(res));
      WHBLogPrintf("red: conexion a %.60s... fallo: %s", url, error);
      curl_easy_cleanup(c);
      return NULL;
   }
   return c;
}

void red_conexion_cerrar(void *c)
{
   if (c) {
      curl_easy_cleanup((CURL *)c);
   }
}

void red_liberar(RedRespuesta *r)
{
   free(r->cuerpo);
   r->cuerpo = NULL;
   r->largo = 0;
}

char *red_formulario(const char *const *pares)
{
   size_t total = 1;
   char *partes[32];
   int n = 0;
   for (int i = 0; pares[i] && pares[i + 1] && n < 32; i += 2) {
      char *k = curl_easy_escape(NULL, pares[i], 0);
      char *v = curl_easy_escape(NULL, pares[i + 1], 0);
      if (!k || !v) {
         curl_free(k);
         curl_free(v);
         continue;
      }
      size_t largo = strlen(k) + strlen(v) + 2;
      partes[n] = malloc(largo);
      if (partes[n]) {
         snprintf(partes[n], largo, "%s=%s", k, v);
         total += largo;
         n++;
      }
      curl_free(k);
      curl_free(v);
   }
   char *out = malloc(total);
   if (out) {
      out[0] = 0;
      for (int i = 0; i < n; i++) {
         if (i) {
            strcat(out, "&");
         }
         strcat(out, partes[i]);
      }
   }
   for (int i = 0; i < n; i++) {
      free(partes[i]);
   }
   return out;
}
