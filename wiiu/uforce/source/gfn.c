#include "gfn.h"

#include "gfn_interno.h"
#include "idioma.h"
#include "json.h"
#include "partida.h"
#include "plat_wiiu.h"
#include "red.h"

#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <whb/log.h>

#include <malloc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

// ---------------------------------------------------------------- lo que se le dice a NVIDIA
//
// Inicio de sesion con codigo: el cliente OAuth de la Steam Deck es el unico que se ha visto aceptar el "device
// code"; OpenNOW-Vita y Kasumi usan el mismo (y gfn_restest.py).
#define LOGIN_CLIENT_ID "q61ddeJrVt7O90Nl-P-N7I36yctih4Ml6FyXLrb6j-U"
#define LOGIN_IDP_ID    "PDiAhv2kJTFeQ7WOPqiQ2tRZ7lGhR2X11dXvM4TZSxg" // NVIDIA (no un socio de la Alianza GFN)
#define LOGIN_SCOPE     "openid consent email tk_client age"
#define LOGIN_NOMBRE    "UForce" // lo que muestra la pagina de NVIDIA al escribir el codigo
#define LOGIN_UA                                                                                                \
   "User-Agent: Mozilla/5.0 (X11; Linux x86_64; Steam Deck) AppleWebKit/537.36 (KHTML, like Gecko) "           \
   "Chrome/128.0.0.0 Safari/537.36"
// Lo demas se presenta como el cliente web (play.geforcenow.com).
#define WEB_CLIENT_ID   "ec7e38d4-03af-4b58-b131-cfb0495903ab"
#define WEB_VERSION     GFN_WEB_VERSION
#define PLAY            GFN_PLAY
// Los nombres del catalogo: en ingles (con es_MX la biblioteca respondio igual en la PC, pero en_US es lo probado).
#define CATALOGO_IDIOMA "en_US"
#define POR_PAGINA      200
#define PAGINAS_MAX     2

#define T_FORM "application/x-www-form-urlencoded"
#define T_JSON "application/json"

static char sUrlLogin[160] = "https://login.nvidia.com";
static char sUrlCloudmatch[160] = "https://prod.cloudmatchbeta.nvidiagrid.net";
static char sUrlGraphql[160] = "https://games.geforce.com/graphql";
static char sCarpeta[160] = "fs:/vol/external01/wiiu/uforce";

#define PILA (512 * 1024)

enum
{
   PEDIDO_NADA,
   PEDIDO_CONECTAR,
   PEDIDO_CERRAR,
   PEDIDO_JUGAR,
};

static OSThread *sHilo;
static uint8_t *sPila;
static OSMutex sMutex;
static volatile int sPedido;
static volatile int sSalir;
static volatile int sDejar;   // el usuario quiere dejar de jugar (o cancelar mientras se prepara)
static volatile int sEnJuego; // el hilo de red esta en jugar()
static GfnInfo sInfo; // protegido por sMutex
static char sPedidoApp[16], sPedidoNombre[96]; // lo que pidio gfn_jugar (sMutex)

// La cuenta. Solo los toca el hilo de red. Nunca van al registro.
static char sDispositivo[40]; // x-device-id: el mismo siempre (se guarda en la SD)
static char *sRefresh, *sClientToken, *sAcceso, *sIdToken;
static char sSub[96];

// Biblioteca mientras se arma (hilo de red).
static GfnJuego sJuegos[GFN_MAX_JUEGOS];
static int sNumJuegos;

uint64_t gfn_ahora_ms(void)
{
   return (uint64_t)OSTicksToMilliseconds(OSGetTime());
}

#ifdef GFN_PRUEBA_PC
void gfn_prueba_urls(const char *login, const char *cloudmatch, const char *graphql, const char *carpeta)
{
   snprintf(sUrlLogin, sizeof(sUrlLogin), "%s", login);
   snprintf(sUrlCloudmatch, sizeof(sUrlCloudmatch), "%s", cloudmatch);
   snprintf(sUrlGraphql, sizeof(sUrlGraphql), "%s", graphql);
   snprintf(sCarpeta, sizeof(sCarpeta), "%s", carpeta);
}
#endif

// ---------------------------------------------------------------- estado compartido

static void poner_paso(const char *paso)
{
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_TRABAJANDO;
   snprintf(sInfo.paso, sizeof(sInfo.paso), "%s", T(paso));
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   WHBLogPrintf("gfn: %s", paso);
}

static void poner_error(const char *error, const char *detalle)
{
   if (sEnJuego) {
      // (renovar el token durante una partida: el error lo cuenta partida.c con su propio mensaje)
      WHBLogPrintf("gfn: %s | %s", error, detalle ? detalle : "");
      return;
   }
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_ERROR;
   snprintf(sInfo.error, sizeof(sInfo.error), "%s", T(error));
   snprintf(sInfo.detalle, sizeof(sInfo.detalle), "%s", detalle ? T(detalle) : "");
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   WHBLogPrintf("gfn ERROR: %s | %s", error, detalle ? detalle : "");
}

static void poner_codigo(const char *codigo, const char *pagina, const char *enlace, uint64_t venceMs)
{
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_CODIGO;
   snprintf(sInfo.codigo, sizeof(sInfo.codigo), "%s", codigo);
   snprintf(sInfo.pagina, sizeof(sInfo.pagina), "%s", pagina);
   snprintf(sInfo.enlace, sizeof(sInfo.enlace), "%s", enlace ? enlace : "");
   sInfo.venceMs = venceMs;
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   WHBLogPrintf("gfn: codigo %s en %s%s", codigo, pagina, enlace && *enlace ? " (con QR)" : "");
}

static void poner_cuenta(const char *cuenta, const char *servidor)
{
   OSLockMutex(&sMutex);
   if (cuenta) {
      snprintf(sInfo.cuenta, sizeof(sInfo.cuenta), "%s", cuenta);
   }
   if (servidor) {
      snprintf(sInfo.servidor, sizeof(sInfo.servidor), "%s", servidor);
   }
   sInfo.version++;
   OSUnlockMutex(&sMutex);
}

static void poner_listo(void)
{
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_LISTO;
   sInfo.numJuegos = sNumJuegos;
   memcpy(sInfo.juegos, sJuegos, sizeof(GfnJuego) * (size_t)sNumJuegos);
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   WHBLogPrintf("gfn: listo, %d juegos", sNumJuegos);
}

void gfn_info(GfnInfo *info)
{
   OSLockMutex(&sMutex);
   if (info->version != sInfo.version) {
      memcpy(info, &sInfo, sizeof(*info));
   }
   OSUnlockMutex(&sMutex);
}

// ---------------------------------------------------------------- utilidades

// Espera en pedazos de 100 ms. Devuelve 1 si hay que salir de la app.
static int esperar_ms(uint32_t ms)
{
   while (ms > 0 && !sSalir) {
      uint32_t p = ms > 100 ? 100 : ms;
      OSSleepTicks(OSMillisecondsToTicks(p));
      ms -= p;
   }
   return sSalir;
}

static char *armar(const char *fmt, ...)
{
   va_list ap;
   va_start(ap, fmt);
   int n = vsnprintf(NULL, 0, fmt, ap);
   va_end(ap);
   if (n < 0) {
      return NULL;
   }
   char *s = malloc((size_t)n + 1);
   if (!s) {
      return NULL;
   }
   va_start(ap, fmt);
   vsnprintf(s, (size_t)n + 1, fmt, ap);
   va_end(ap);
   return s;
}

// s como cadena JSON con comillas (malloc).
static char *comillas(const char *s)
{
   size_t n = json_escapar(NULL, 0, s ? s : "");
   char *d = malloc(n + 1);
   if (d) {
      json_escapar(d, n + 1, s ? s : "");
   }
   return d;
}

static void sin_saltos(char *s)
{
   for (; *s; s++) {
      if ((unsigned char)*s < 0x20) {
         *s = ' ';
      }
   }
}

static void cambiar(char **dst, const char *s)
{
   free(*dst);
   *dst = s && *s ? strdup(s) : NULL;
}

// Texto de un campo que puede venir como texto o como numero (los id del catalogo). "" si no hay.
static void texto_o_numero(const Json *obj, const char *clave, char *d, size_t n)
{
   Json *c = json_campo(obj, clave);
   if (c && c->tipo == JSON_TEXTO && c->texto) {
      snprintf(d, n, "%s", c->texto);
   } else if (c && c->tipo == JSON_NUMERO) {
      snprintf(d, n, "%.0f", c->numero);
   } else if (n) {
      d[0] = 0;
   }
}

// Detalle legible de una respuesta fallida: OAuth (error/error_description), CloudMatch (requestStatus), GraphQL
// (errors[0].message) o el inicio del cuerpo.
static void detalle_de(char *d, size_t n, const RedRespuesta *r)
{
   if (r->estado == 0) {
      snprintf(d, n, T("Sin respuesta del servidor: %s"), r->error);
      return;
   }
   Json *j = json_leer(r->cuerpo);
   const char *err = json_texto(j, "error");
   const char *desc = json_texto(j, "error_description");
   Json *rs = json_campo(j, "requestStatus");
   Json *ge = json_elemento(json_campo(j, "errors"), 0);
   if (err) {
      snprintf(d, n, "HTTP %ld: %s%s%.200s", r->estado, err, desc ? " - " : "", desc ? desc : "");
   } else if (rs) {
      const char *sd = json_texto(rs, "statusDescription");
      snprintf(d, n, "HTTP %ld: statusCode %.0f %s", r->estado, json_numero(rs, "statusCode", 0.0), sd ? sd : "");
   } else if (ge && json_texto(ge, "message")) {
      snprintf(d, n, "HTTP %ld: %.240s", r->estado, json_texto(ge, "message"));
   } else {
      snprintf(d, n, "HTTP %ld: %.200s", r->estado, r->cuerpo && r->cuerpo[0] ? r->cuerpo : "(sin cuerpo)");
   }
   json_liberar(j);
   sin_saltos(d);
}

static void fallo(const char *error, const RedRespuesta *r)
{
   char d[320];
   if (r->relojMal) {
      // Los certificados se revisan contra el reloj de la consola: si esta mal, ninguna conexion segura sirve.
      char fecha[64];
      red_fecha_consola(fecha, sizeof(fecha));
      snprintf(d, sizeof(d),
               T("La consola dice que hoy es %s, y con esa fecha los certificados de NVIDIA %s. Pon la fecha y la "
                 "hora correctas en Configuración de la consola (Fecha y hora) y presiona A."),
               fecha, T(r->relojMal == 1 ? "todavía no son válidos" : "ya vencieron"));
      poner_error(r->relojMal == 1 ? "La fecha de la consola está atrasada" : "La fecha de la consola está adelantada",
                  d);
      return;
   }
   detalle_de(d, sizeof(d), r);
   poner_error(error, d);
}

// Hace la peticion y lee el JSON. 0 si llego 2xx con JSON; si no, deja el error en pantalla y devuelve -1.
static int pedir_json(const char *que, const char *metodo, const char *url, const char *cuerpo, const char *tipo,
                      const char *const *cabeceras, Json **out)
{
   RedRespuesta r;
   *out = NULL;
   if (red_pedir(metodo, url, cuerpo, tipo, cabeceras, &r) != 0 || r.estado < 200 || r.estado >= 300) {
      if (!sSalir) {
         fallo(que, &r);
      }
      red_liberar(&r);
      return -1;
   }
   *out = json_leer(r.cuerpo);
   if (!*out) {
      char d[320];
      snprintf(d, sizeof(d), T("HTTP %ld, pero la respuesta no es JSON: %.120s"), r.estado, r.cuerpo ? r.cuerpo : "");
      sin_saltos(d);
      poner_error(que, d);
      red_liberar(&r);
      return -1;
   }
   red_liberar(&r);
   return 0;
}

// ---------------------------------------------------------------- JWT (solo para leer quien es)

static int b64url_valor(char c)
{
   if (c >= 'A' && c <= 'Z') {
      return c - 'A';
   }
   if (c >= 'a' && c <= 'z') {
      return c - 'a' + 26;
   }
   if (c >= '0' && c <= '9') {
      return c - '0' + 52;
   }
   if (c == '-' || c == '+') {
      return 62;
   }
   if (c == '_' || c == '/') {
      return 63;
   }
   return -1;
}

// Las "claims" de un JWT (la parte del medio) como JSON, o NULL. Sin verificar la firma: solo es para mostrar.
static Json *jwt_claims(const char *jwt)
{
   const char *p = jwt ? strchr(jwt, '.') : NULL;
   const char *fin = p ? strchr(p + 1, '.') : NULL;
   if (!p || !fin || fin - p > 8192) {
      return NULL;
   }
   p++;
   size_t n = (size_t)(fin - p);
   char *out = malloc(n * 3 / 4 + 4);
   if (!out) {
      return NULL;
   }
   size_t k = 0;
   uint32_t acum = 0;
   int bits = 0;
   for (size_t i = 0; i < n; i++) {
      int v = b64url_valor(p[i]);
      if (v < 0) {
         break;
      }
      acum = (acum << 6) | (uint32_t)v;
      bits += 6;
      if (bits >= 8) {
         bits -= 8;
         out[k++] = (char)((acum >> bits) & 0xFF);
      }
   }
   out[k] = 0;
   Json *j = json_leer(out);
   free(out);
   return j;
}

// Lo que se muestra arriba a la derecha: el nombre de la cuenta, si no la parte de antes de la @ del correo.
static void leer_cuenta(void)
{
   Json *c = jwt_claims(sIdToken ? sIdToken : sAcceso);
   const char *sub = json_texto(c, "sub");
   if (sub) {
      snprintf(sSub, sizeof(sSub), "%s", sub);
   }
   const char *claves[] = {"preferred_username", "name", "nickname"};
   const char *nombre = NULL;
   for (unsigned i = 0; i < sizeof(claves) / sizeof(claves[0]) && !nombre; i++) {
      const char *v = json_texto(c, claves[i]);
      nombre = v && *v ? v : NULL;
   }
   char cuenta[64] = "";
   if (nombre) {
      snprintf(cuenta, sizeof(cuenta), "%s", nombre);
   } else if (json_texto(c, "email")) {
      snprintf(cuenta, sizeof(cuenta), "%s", json_texto(c, "email"));
      char *arroba = strchr(cuenta, '@');
      if (arroba) {
         *arroba = 0;
      }
   }
   poner_cuenta(cuenta, NULL);
   json_liberar(c);
}

// ---------------------------------------------------------------- sesion guardada en la SD

static void ruta_sesion(char *d, size_t n)
{
   snprintf(d, n, "%s/cuenta.json", sCarpeta);
}

static void nuevo_dispositivo(void)
{
   // splitmix64 con la hora y una direccion de la pila: solo tiene que ser distinto de otras consolas
   uint64_t x = (uint64_t)OSGetTime() ^ ((uint64_t)(uintptr_t)&x << 17) ^ 0x9E3779B97F4A7C15ull;
   for (int i = 0; i < 2; i++) {
      x += 0x9E3779B97F4A7C15ull;
      uint64_t z = x;
      z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
      z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
      z ^= z >> 31;
      snprintf(sDispositivo + i * 16, sizeof(sDispositivo) - (size_t)i * 16, "%016llx", (unsigned long long)z);
   }
}

static void sesion_leer(void)
{
   char ruta[200];
   ruta_sesion(ruta, sizeof(ruta));
   FILE *f = fopen(ruta, "rb");
   char *buf = f ? malloc(32768) : NULL;
   size_t n = buf ? fread(buf, 1, 32767, f) : 0;
   if (f) {
      fclose(f);
   }
   if (buf) {
      buf[n] = 0;
      Json *j = json_leer(buf);
      const char *d = json_texto(j, "device_id");
      if (d && strlen(d) < sizeof(sDispositivo)) {
         snprintf(sDispositivo, sizeof(sDispositivo), "%s", d);
      }
      cambiar(&sRefresh, json_texto(j, "refresh_token"));
      cambiar(&sClientToken, json_texto(j, "client_token"));
      const char *sub = json_texto(j, "sub");
      snprintf(sSub, sizeof(sSub), "%s", sub ? sub : "");
      json_liberar(j);
      free(buf);
   }
   if (!sDispositivo[0]) {
      nuevo_dispositivo();
   }
}

static void sesion_guardar(void)
{
   mkdir("fs:/vol/external01/wiiu", 0777);
   mkdir(sCarpeta, 0777);
   char *d = comillas(sDispositivo), *r = comillas(sRefresh), *c = comillas(sClientToken), *s = comillas(sSub);
   char ruta[200], tmp[208];
   ruta_sesion(ruta, sizeof(ruta));
   snprintf(tmp, sizeof(tmp), "%s.tmp", ruta);
   FILE *f = fopen(tmp, "wb");
   int ok = f && d && r && c && s;
   if (ok) {
      ok = fprintf(f, "{\"device_id\":%s,\"refresh_token\":%s,\"client_token\":%s,\"sub\":%s}\n", d, r, c, s) > 0;
   }
   if (f) {
      ok = fclose(f) == 0 && ok;
   }
   if (ok) {
      remove(ruta);
      ok = rename(tmp, ruta) == 0;
   }
   if (!ok) {
      remove(tmp);
      WHBLogPrint("gfn: no se pudo guardar la sesion en la SD");
   }
   free(d);
   free(r);
   free(c);
   free(s);
}

// Cerrar sesion: se olvidan las credenciales (el id del dispositivo se queda).
static void sesion_borrar(void)
{
   cambiar(&sRefresh, NULL);
   cambiar(&sClientToken, NULL);
   cambiar(&sAcceso, NULL);
   cambiar(&sIdToken, NULL);
   sSub[0] = 0;
   sesion_guardar();
}

// ---------------------------------------------------------------- cuenta de NVIDIA

static const char *const CAB_LOGIN[] = {"Accept: application/json, text/plain, */*", "Origin: " PLAY,
                                        "Referer: " PLAY "/", LOGIN_UA, NULL};

// Toma lo que devolvio /token. 0 si trae access_token.
static int aplicar_tokens(const Json *t)
{
   const char *at = json_texto(t, "access_token");
   if (!at || !*at) {
      return -1;
   }
   cambiar(&sAcceso, at);
   cambiar(&sIdToken, json_texto(t, "id_token")); // sin id_token nuevo se usa el access_token (como Kasumi)
   if (json_texto(t, "refresh_token")) {
      cambiar(&sRefresh, json_texto(t, "refresh_token"));
   }
   if (json_texto(t, "client_token")) {
      cambiar(&sClientToken, json_texto(t, "client_token"));
   }
   leer_cuenta();
   return 0;
}

// La credencial larga (~90 dias) que renueva la sesion sin volver a pedir el codigo.
static void pedir_client_token(void)
{
   char *aut = armar("Authorization: Bearer %s", sAcceso);
   char *url = armar("%s/client_token", sUrlLogin);
   const char *cab[] = {CAB_LOGIN[0], CAB_LOGIN[1], CAB_LOGIN[2], CAB_LOGIN[3], aut, NULL};
   RedRespuesta r;
   if (red_pedir("GET", url, NULL, NULL, cab, &r) == 0 && r.estado == 200) {
      Json *j = json_leer(r.cuerpo);
      cambiar(&sClientToken, json_texto(j, "client_token"));
      json_liberar(j);
   }
   WHBLogPrintf("gfn: credencial larga: %s (HTTP %ld)", sClientToken ? "si" : "no", r.estado);
   red_liberar(&r);
   free(url);
   free(aut);
}

static int pedir_token(const char *const *pares, RedRespuesta *r)
{
   char *form = red_formulario(pares);
   char *url = armar("%s/token", sUrlLogin);
   int ok = red_pedir("POST", url, form, T_FORM, CAB_LOGIN, r);
   free(url);
   free(form);
   return ok;
}

// Con lo guardado: 0 = listo, 1 = ya no sirve (pedir codigo), -1 = error (ya en pantalla)
static int renovar(void)
{
   for (int k = 0; k < 2; k++) {
      const char *pares[12];
      int n = 0;
      if (k == 0) {
         if (!sClientToken || !sSub[0]) {
            continue;
         }
         pares[n++] = "grant_type";
         pares[n++] = "urn:ietf:params:oauth:grant-type:client_token";
         pares[n++] = "client_token";
         pares[n++] = sClientToken;
         pares[n++] = "client_id";
         pares[n++] = LOGIN_CLIENT_ID;
         pares[n++] = "sub";
         pares[n++] = sSub;
      } else {
         if (!sRefresh) {
            continue;
         }
         pares[n++] = "grant_type";
         pares[n++] = "refresh_token";
         pares[n++] = "refresh_token";
         pares[n++] = sRefresh;
         pares[n++] = "client_id";
         pares[n++] = LOGIN_CLIENT_ID;
      }
      pares[n] = NULL;
      RedRespuesta r;
      if (pedir_token(pares, &r) != 0 || r.estado == 0 || r.estado >= 500) {
         if (!sSalir) {
            fallo("No se pudo conectar con NVIDIA", &r);
         }
         red_liberar(&r);
         return -1;
      }
      Json *j = json_leer(r.cuerpo);
      int ok = r.estado == 200 && aplicar_tokens(j) == 0;
      if (!ok) {
         WHBLogPrintf("gfn: renovacion %s rechazada (HTTP %ld %s)", k == 0 ? "client_token" : "refresh_token",
                      r.estado, json_texto(j, "error") ? json_texto(j, "error") : "");
      }
      json_liberar(j);
      red_liberar(&r);
      if (ok) {
         if (!sClientToken) {
            pedir_client_token();
         }
         sesion_guardar();
         WHBLogPrintf("gfn: sesion renovada (%s)", k == 0 ? "client_token" : "refresh_token");
         return 0;
      }
   }
   return 1;
}

// "https://static-login.nvidia.com/service/gfn/pin" -> "static-login.nvidia.com/service/gfn/pin"
static void pagina_corta(char *d, size_t n, const char *url)
{
   const char *p = url;
   if (strncmp(p, "https://", 8) == 0) {
      p += 8;
   } else if (strncmp(p, "http://", 7) == 0) {
      p += 7;
   }
   if (strncmp(p, "www.", 4) == 0) {
      p += 4;
   }
   snprintf(d, n, "%s", p);
   size_t l = strlen(d);
   if (l && d[l - 1] == '/') {
      d[l - 1] = 0;
   }
}

// Inicio de sesion con codigo: la pantalla muestra el codigo (y un QR) y aqui se espera a que la persona lo escriba.
// 0 = listo, -1 = error (ya en pantalla) o salir.
static int codigo(void)
{
   for (;;) { // un codigo nuevo cada vez que vence
      poner_paso("Pidiendo un código para iniciar sesión...");
      const char *pares[] = {"client_id", LOGIN_CLIENT_ID, "scope", LOGIN_SCOPE, "device_id", sDispositivo,
                             "display_name", LOGIN_NOMBRE, "idp_id", LOGIN_IDP_ID, NULL};
      char *form = red_formulario(pares);
      char *disp = armar("x-device-id: %s", sDispositivo);
      const char *cab[] = {CAB_LOGIN[0], CAB_LOGIN[1], CAB_LOGIN[2], CAB_LOGIN[3], disp,
                           "nv-client-id: " LOGIN_CLIENT_ID, "nv-client-streamer: WEBRTC", "nv-client-type: BROWSER",
                           "nv-client-platform-name: browser", "nv-browser-type: CHROME", "nv-device-os: STEAMOS",
                           "nv-device-type: CONSOLE", "nv-device-model: STEAMDECK", "nv-device-make: VALVE", NULL};
      char *url = armar("%s/device/authorize", sUrlLogin);
      Json *dc = NULL;
      int ok = pedir_json("No se pudo pedir el código de inicio de sesión", "POST", url, form, T_FORM, cab, &dc);
      free(url);
      free(disp);
      free(form);
      if (ok != 0) {
         return -1;
      }
      const char *user = json_texto(dc, "user_code");
      const char *dispositivo = json_texto(dc, "device_code");
      const char *uri = json_texto(dc, "verification_uri");
      const char *completa = json_texto(dc, "verification_uri_complete");
      if (!user || !dispositivo || (!uri && !completa)) {
         poner_error("NVIDIA no mandó el código", "Falta user_code, device_code o verification_uri");
         json_liberar(dc);
         return -1;
      }
      char pagina[96];
      pagina_corta(pagina, sizeof(pagina), uri ? uri : completa);
      uint32_t intervalo = (uint32_t)json_numero(dc, "interval", 5.0);
      uint64_t vence = gfn_ahora_ms() + (uint64_t)json_numero(dc, "expires_in", 600.0) * 1000u;
      char *dcod = strdup(dispositivo);
      poner_codigo(user, pagina, completa, vence);
      json_liberar(dc);
      if (intervalo < 1) {
         intervalo = 5;
      }

      int fallosSeguidos = 0;
      for (;;) {
         if (esperar_ms(intervalo * 1000u)) {
            free(dcod);
            return -1;
         }
         if (gfn_ahora_ms() >= vence) {
            WHBLogPrint("gfn: el codigo vencio, pidiendo otro");
            break;
         }
         const char *p2[] = {"grant_type", "urn:ietf:params:oauth:grant-type:device_code", "device_code", dcod,
                             "client_id", LOGIN_CLIENT_ID, NULL};
         RedRespuesta r;
         int ok2 = pedir_token(p2, &r);
         if (ok2 != 0 || r.estado == 0 || r.estado >= 500) {
            if (sSalir) {
               red_liberar(&r);
               free(dcod);
               return -1;
            }
            if (++fallosSeguidos >= 6) { // ~30 s sin red
               fallo("Se perdió la conexión mientras esperaba el código", &r);
               red_liberar(&r);
               free(dcod);
               return -1;
            }
            red_liberar(&r);
            continue;
         }
         fallosSeguidos = 0;
         Json *t = json_leer(r.cuerpo);
         if (r.estado == 200 && aplicar_tokens(t) == 0) {
            json_liberar(t);
            red_liberar(&r);
            free(dcod);
            if (!sClientToken) {
               pedir_client_token();
            }
            sesion_guardar();
            WHBLogPrint("gfn: sesion iniciada con codigo");
            return 0;
         }
         const char *e = json_texto(t, "error");
         if (e && strcmp(e, "authorization_pending") == 0) {
            // sigue esperando
         } else if (e && strcmp(e, "slow_down") == 0) {
            intervalo += 5;
         } else if (e && strcmp(e, "expired_token") == 0) {
            json_liberar(t);
            red_liberar(&r);
            break;
         } else if (e && (strcmp(e, "access_denied") == 0 || strcmp(e, "authorization_declined") == 0)) {
            poner_error("Se canceló el inicio de sesión", "En la página se eligió no dar permiso. Presiona A para "
                                                          "intentar de nuevo.");
            json_liberar(t);
            red_liberar(&r);
            free(dcod);
            return -1;
         } else {
            fallo("NVIDIA rechazó el inicio de sesión", &r);
            json_liberar(t);
            red_liberar(&r);
            free(dcod);
            return -1;
         }
         json_liberar(t);
         red_liberar(&r);
      }
      free(dcod);
   }
}

// ---------------------------------------------------------------- servidor y biblioteca

static const char *portador(void)
{
   return sIdToken ? sIdToken : sAcceso;
}

// La zona de servidores de la cuenta (vpcId), que pide el catalogo. "GFN-PC" si CloudMatch no la dice.
static void pedir_servidor(char *vpc, size_t n)
{
   char *aut = armar("Authorization: GFNJWT %s", portador());
   char *url = armar("%s/v2/serverInfo", sUrlCloudmatch);
   const char *cab[] = {"Accept: application/json", aut, "nv-client-id: " WEB_CLIENT_ID, "nv-client-type: BROWSER",
                        "nv-client-version: " WEB_VERSION, "nv-client-streamer: WEBRTC", "nv-device-os: WINDOWS",
                        "nv-device-type: DESKTOP", NULL};
   RedRespuesta r;
   const char *sid = NULL;
   Json *j = NULL;
   if (red_pedir("GET", url, NULL, NULL, cab, &r) == 0 && r.estado == 200) {
      j = json_leer(r.cuerpo);
      sid = json_texto(json_campo(j, "requestStatus"), "serverId");
   }
   snprintf(vpc, n, "%s", sid && *sid ? sid : "GFN-PC");
   if (!sid) {
      WHBLogPrintf("gfn: serverInfo no dio la zona (HTTP %ld %s); uso GFN-PC", r.estado, r.error);
   }
   json_liberar(j);
   red_liberar(&r);
   free(url);
   free(aut);
}

static int por_nombre(const void *a, const void *b)
{
   return strcasecmp(((const GfnJuego *)a)->nombre, ((const GfnJuego *)b)->nombre);
}

// Las imagenes llegan como texto o como lista de textos.
static const char *primera_imagen(const Json *imagenes, const char *clave)
{
   Json *c = json_campo(imagenes, clave);
   if (c && c->tipo == JSON_TEXTO) {
      return c->texto;
   }
   Json *e = json_elemento(c, 0);
   return e && e->tipo == JSON_TEXTO ? e->texto : NULL;
}

// Un juego de la biblioteca. 0 si se agrego.
static int agregar_juego(const Json *it)
{
   if (sNumJuegos >= GFN_MAX_JUEGOS) {
      return -1;
   }
   const char *titulo = json_texto(it, "title");
   Json *vars = json_campo(it, "variants");
   GfnJuego *jg = &sJuegos[sNumJuegos];
   memset(jg, 0, sizeof(*jg));
   for (int i = 0; i < json_cuantos(vars) && jg->numVariantes < GFN_MAX_TIENDAS; i++) {
      Json *v = json_elemento(vars, i);
      GfnVariante *gv = &jg->var[jg->numVariantes];
      texto_o_numero(v, "id", gv->id, sizeof(gv->id));
      if (!gv->id[0] || strspn(gv->id, "0123456789") != strlen(gv->id)) {
         continue; // solo los que CloudMatch entiende (numero)
      }
      const char *tienda = json_texto(v, "appStore");
      snprintf(gv->tienda, sizeof(gv->tienda), "%s", tienda ? tienda : "");
      Json *lib = json_ruta(v, "gfn.library");
      Json *lp = json_campo(lib, "lastPlayedDate");
      gv->jugado = lp && lp->tipo == JSON_TEXTO && lp->texto && lp->texto[0];
      if (gv->jugado && !jg->var[jg->elegida].jugado) {
         jg->elegida = jg->numVariantes;
      }
      jg->numVariantes++;
   }
   if (jg->numVariantes == 0) {
      return -1;
   }
   snprintf(jg->nombre, sizeof(jg->nombre), "%s", titulo && *titulo ? titulo : jg->var[0].id);
   Json *im = json_campo(it, "images");
   const char *claves[] = {"GAME_BOX_ART", "KEY_IMAGE", "KEY_ART"};
   for (unsigned k = 0; k < sizeof(claves) / sizeof(claves[0]) && !jg->imagen[0]; k++) {
      const char *u = primera_imagen(im, claves[k]);
      if (u && *u && strlen(u) < sizeof(jg->imagen)) {
         snprintf(jg->imagen, sizeof(jg->imagen), "%s", u);
      }
   }
   sNumJuegos++;
   return 0;
}

#define CATALOGO_CONSULTA                                                                                       \
   "query GetLibrary($vpcId: String!, $locale: String!, $sortString: String!, $fetchCount: Int!, $cursor: "     \
   "String!, $filters: AppFilterFields!) { apps(vpcId: $vpcId, language: $locale, orderBy: $sortString, first: " \
   "$fetchCount, after: $cursor, filters: $filters) { items { id title variants { id appStore gfn { library { "   \
   "lastPlayedDate } } } images { GAME_BOX_ART KEY_IMAGE KEY_ART } } pageInfo { hasNextPage endCursor "          \
   "totalCount } } }"

static int cargar_biblioteca(const char *vpc)
{
   poner_paso("Buscando tus juegos...");
   sNumJuegos = 0;
   char *aut = armar("Authorization: GFNJWT %s", portador());
   const char *cab[] = {"Accept: application/json, text/plain, */*", "Origin: " PLAY, "Referer: " PLAY "/", aut,
                        "nv-client-id: " WEB_CLIENT_ID, "nv-client-type: NATIVE", "nv-client-version: " WEB_VERSION,
                        "nv-client-streamer: NVIDIA-CLASSIC", "nv-device-os: WINDOWS", "nv-device-type: DESKTOP",
                        "nv-device-make: UNKNOWN", "nv-device-model: UNKNOWN", "nv-browser-type: CHROME", NULL};
   char *consulta = comillas(CATALOGO_CONSULTA);
   char *vpcq = comillas(vpc);
   char cursor[256] = "";
   int total = -1, res = 0;
   for (int pagina = 0; pagina < PAGINAS_MAX; pagina++) {
      char *cq = comillas(cursor);
      char *cuerpo = armar("{\"query\":%s,\"variables\":{\"vpcId\":%s,\"locale\":\"" CATALOGO_IDIOMA "\","
                           "\"sortString\":\"itemMetadata.relevance:DESC,sortName:ASC\",\"fetchCount\":%d,"
                           "\"cursor\":%s,\"filters\":{\"variants\":{\"gfn\":{\"library\":{\"status\":{"
                           "\"notEquals\":\"NOT_OWNED\"}}}}}}}",
                           consulta, vpcq, POR_PAGINA, cq);
      free(cq);
      Json *j = NULL;
      int ok = pedir_json("No se pudo leer tu biblioteca de juegos", "POST", sUrlGraphql, cuerpo, T_JSON, cab, &j);
      free(cuerpo);
      if (ok != 0) {
         res = -1;
         break;
      }
      Json *errores = json_campo(j, "errors");
      Json *apps = json_ruta(j, "data.apps");
      if (json_cuantos(errores) > 0 || !apps) {
         const char *m = json_texto(json_elemento(errores, 0), "message");
         char d[320];
         snprintf(d, sizeof(d), "GraphQL: %.280s", m ? m : "la respuesta no trae data.apps");
         sin_saltos(d);
         poner_error("No se pudo leer tu biblioteca de juegos", d);
         json_liberar(j);
         res = -1;
         break;
      }
      Json *items = json_campo(apps, "items");
      for (int i = 0; i < json_cuantos(items); i++) {
         agregar_juego(json_elemento(items, i));
      }
      Json *pi = json_campo(apps, "pageInfo");
      total = (int)json_numero(pi, "totalCount", (double)total);
      const char *fin = json_texto(pi, "endCursor");
      int mas = json_verdad(pi, "hasNextPage") && fin && *fin && strlen(fin) < sizeof(cursor);
      if (mas) {
         snprintf(cursor, sizeof(cursor), "%s", fin);
      }
      json_liberar(j);
      if (!mas || sNumJuegos >= GFN_MAX_JUEGOS) {
         break;
      }
   }
   free(vpcq);
   free(consulta);
   free(aut);
   if (res != 0) {
      return -1;
   }
   qsort(sJuegos, (size_t)sNumJuegos, sizeof(GfnJuego), por_nombre);
   int conImagen = 0;
   for (int k = 0; k < sNumJuegos; k++) {
      conImagen += sJuegos[k].imagen[0] != 0;
   }
   WHBLogPrintf("gfn: biblioteca: %d juegos (NVIDIA dice %d), %d con caratula", sNumJuegos, total, conImagen);
   if (sNumJuegos > 0) {
      WHBLogPrintf("gfn: por ejemplo %s: %s %s, caratula %.90s", sJuegos[0].nombre, sJuegos[0].var[0].tienda,
                   sJuegos[0].var[0].id, sJuegos[0].imagen[0] ? sJuegos[0].imagen : "-");
   }
   return 0;
}

// ---------------------------------------------------------------- el trabajo completo

static void conectar(void)
{
   // en el mismo paso que se vacia la lista, para que la pantalla nunca vea "lista" sin juegos
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_TRABAJANDO;
   snprintf(sInfo.paso, sizeof(sInfo.paso), "%s", T("Preparando..."));
   sInfo.numJuegos = 0;
   sInfo.error[0] = sInfo.detalle[0] = 0;
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   sNumJuegos = 0;

   if (!sDispositivo[0]) {
      sesion_leer();
   }
   int listo = 0;
   if (sClientToken || sRefresh) {
      poner_paso("Renovando tu sesión...");
      int r = renovar();
      if (r < 0) {
         return;
      }
      listo = r == 0;
      if (!listo) {
         WHBLogPrint("gfn: la sesion guardada ya no sirve: pido codigo");
         sesion_borrar();
      }
   }
   if (!listo && codigo() != 0) {
      return;
   }
   poner_paso("Buscando tu servidor de GeForce NOW...");
   char vpc[32];
   pedir_servidor(vpc, sizeof(vpc));
   poner_cuenta(NULL, vpc);
   WHBLogPrintf("gfn: zona %s", vpc);
   if (sSalir || cargar_biblioteca(vpc) != 0) {
      return;
   }
   poner_listo();
}

// ---------------------------------------------------------------- jugar (partida.c, en este hilo)

const char *gfn_i_jwt(void)
{
   return portador() ? portador() : "";
}

const char *gfn_i_dispositivo(void)
{
   return sDispositivo;
}

const char *gfn_i_cloudmatch(void)
{
   return sUrlCloudmatch;
}

int gfn_i_renovar(void)
{
   return renovar() == 0 ? 0 : -1;
}

int gfn_i_dejar(void)
{
   return sSalir || sDejar;
}

int gfn_i_esperar(uint32_t ms)
{
   while (ms > 0 && !gfn_i_dejar()) {
      uint32_t p = ms > 50 ? 50 : ms;
      OSSleepTicks(OSMillisecondsToTicks(p));
      ms -= p;
   }
   return gfn_i_dejar();
}

void gfn_i_paso(const char *paso)
{
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_PREPARANDO;
   snprintf(sInfo.paso, sizeof(sInfo.paso), "%s", T(paso));
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   WHBLogPrintf("juego: %s", paso);
}

void gfn_i_fila(int lugar)
{
   OSLockMutex(&sMutex);
   sInfo.fila = lugar;
   sInfo.version++;
   OSUnlockMutex(&sMutex);
}

void gfn_i_lugar(const char *lugar)
{
   OSLockMutex(&sMutex);
   snprintf(sInfo.lugarJuego, sizeof(sInfo.lugarJuego), "%s", lugar ? lugar : "");
   sInfo.version++;
   OSUnlockMutex(&sMutex);
}

void gfn_i_sesion(int limiteS)
{
   OSLockMutex(&sMutex);
   sInfo.sesionDesdeMs = gfn_ahora_ms();
   sInfo.limiteS = limiteS;
   sInfo.version++;
   OSUnlockMutex(&sMutex);
}

void gfn_i_jugando(void)
{
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_JUGANDO;
   sInfo.fila = 0;
   sInfo.version++;
   OSUnlockMutex(&sMutex);
}

void gfn_i_fin(const char *error, const char *detalle)
{
   OSLockMutex(&sMutex);
   sInfo.estado = GFN_FIN_JUEGO;
   sInfo.fila = 0;
   snprintf(sInfo.error, sizeof(sInfo.error), "%s", T(error));
   snprintf(sInfo.detalle, sizeof(sInfo.detalle), "%s", detalle ? T(detalle) : "");
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   WHBLogPrintf("juego: FIN: %s | %s", error, detalle ? detalle : "");
}

static void jugar(void)
{
   char app[16], nombre[96];
   OSLockMutex(&sMutex);
   snprintf(app, sizeof(app), "%s", sPedidoApp);
   snprintf(nombre, sizeof(nombre), "%s", sPedidoNombre);
   OSUnlockMutex(&sMutex);
   int fin = 1;
   if (!portador() || !sDispositivo[0]) {
      gfn_i_fin("No hay sesión de GeForce NOW", "Presiona A para volver y actualiza la lista en Opciones (+).");
   } else {
      fin = partida_jugar(app, nombre);
   }
   if (!fin) {
      OSLockMutex(&sMutex);
      sInfo.estado = GFN_LISTO; // la cerro el usuario
      sInfo.fila = 0;
      sInfo.version++;
      OSUnlockMutex(&sMutex);
      WHBLogPrint("juego: de vuelta en la lista");
   }
   sDejar = 0;
}

static int hilo(int argc, void *argv)
{
   (void)argc;
   (void)argv;
   while (!sSalir) {
      int p = sPedido;
      sPedido = PEDIDO_NADA;
      if (p == PEDIDO_JUGAR) {
         sEnJuego = 1;
         jugar();
         sEnJuego = 0;
      } else if (p == PEDIDO_CONECTAR) {
         conectar();
      } else if (p == PEDIDO_CERRAR) {
         WHBLogPrint("gfn: cerrando sesion");
         if (!sDispositivo[0]) {
            sesion_leer();
         }
         sesion_borrar();
         poner_cuenta("", "");
         conectar();
      } else {
         OSSleepTicks(OSMillisecondsToTicks(50));
      }
   }
   return 0;
}

int gfn_iniciar(void)
{
   OSInitMutex(&sMutex);
   sInfo.version = 1;
   sInfo.estado = GFN_TRABAJANDO;
   snprintf(sInfo.paso, sizeof(sInfo.paso), "%s", T("Preparando..."));
   sHilo = memalign(16, sizeof(OSThread));
   sPila = memalign(16, PILA);
   if (!sHilo || !sPila) {
      return -1;
   }
   memset(sHilo, 0, sizeof(OSThread));
   // nucleo 2: el 1 es el del ciclo principal (pantalla y botones)
   if (!OSCreateThread(sHilo, hilo, 0, NULL, sPila + PILA, PILA, 16, OS_THREAD_ATTRIB_AFFINITY_CPU2)) {
      return -1;
   }
   OSSetThreadName(sHilo, "UForce red");
   OSResumeThread(sHilo);
   return 0;
}

void gfn_conectar(void)
{
   sPedido = PEDIDO_CONECTAR;
}

void gfn_cerrar_sesion(void)
{
   sPedido = PEDIDO_CERRAR;
}

void gfn_jugar(int indice, int variante)
{
   OSLockMutex(&sMutex);
   if (sInfo.estado != GFN_LISTO || indice < 0 || indice >= sInfo.numJuegos) {
      OSUnlockMutex(&sMutex);
      return;
   }
   const GfnJuego *j = &sInfo.juegos[indice];
   if (variante < 0 || variante >= j->numVariantes) {
      variante = j->elegida;
   }
   snprintf(sPedidoApp, sizeof(sPedidoApp), "%s", j->var[variante].id);
   snprintf(sPedidoNombre, sizeof(sPedidoNombre), "%s", j->nombre);
   snprintf(sInfo.juego, sizeof(sInfo.juego), "%s", j->nombre);
   sInfo.estado = GFN_PREPARANDO;
   snprintf(sInfo.paso, sizeof(sInfo.paso), "%s", T("Preparando..."));
   sInfo.error[0] = sInfo.detalle[0] = sInfo.lugarJuego[0] = 0;
   sInfo.fila = 0;
   sInfo.sesionDesdeMs = 0;
   sInfo.limiteS = 0;
   sInfo.version++;
   OSUnlockMutex(&sMutex);
   sDejar = 0;
   sPedido = PEDIDO_JUGAR;
}

void gfn_dejar(void)
{
   sDejar = 1;
}

void gfn_volver(void)
{
   OSLockMutex(&sMutex);
   if (sInfo.estado == GFN_FIN_JUEGO) {
      sInfo.estado = GFN_LISTO;
      sInfo.version++;
   }
   OSUnlockMutex(&sMutex);
}

int gfn_terminar(void)
{
   if (!sHilo) {
      return 0;
   }
   // si se esta jugando, que alcance a cerrar la sesion en la nube (DELETE) antes de cortar la red
   if (sEnJuego || sPedido == PEDIDO_JUGAR) {
      sDejar = 1;
      for (int i = 0; i < 60 && (sEnJuego || sPedido == PEDIDO_JUGAR); i++) {
         OSSleepTicks(OSMillisecondsToTicks(50));
      }
   }
   sSalir = 1;
   red_cancelar();
   if (plat_wiiu_esperar_hilo(sHilo, 5000) != 0) {
      WHBLogPrint("gfn: el hilo de red no termino en 5 s");
      return -1; // sigue corriendo: no se libera nada
   }
   free(sHilo);
   free(sPila);
   sHilo = NULL;
   sPila = NULL;
   cambiar(&sRefresh, NULL);
   cambiar(&sClientToken, NULL);
   cambiar(&sAcceso, NULL);
   cambiar(&sIdToken, NULL);
   return 0;
}

const char *gfn_nombre_tienda(const char *clave)
{
   static const struct
   {
      const char *clave, *nombre;
   } TIENDAS[] = {
      {"STEAM", "Steam"},           {"EPIC", "Epic Games Store"},  {"EPIC_GAMES_STORE", "Epic Games Store"},
      {"UPLAY", "Ubisoft Connect"}, {"UBISOFT", "Ubisoft Connect"}, {"ORIGIN", "EA app"},
      {"EA_APP", "EA app"},         {"GOG", "GOG"},                {"BATTLENET", "Battle.net"},
      {"BATTLE_NET", "Battle.net"}, {"MICROSOFT", "Xbox"},         {"XBOX", "Xbox"},
      {"ROCKSTAR", "Rockstar"},     {"NONE", "GeForce NOW"},
   };
   for (unsigned i = 0; clave && i < sizeof(TIENDAS) / sizeof(TIENDAS[0]); i++) {
      if (strcasecmp(clave, TIENDAS[i].clave) == 0) {
         return TIENDAS[i].nombre;
      }
   }
   return clave && *clave ? clave : "?";
}
