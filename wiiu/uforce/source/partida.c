#include "partida.h"

#include "ajustes.h"
#include "gfn_interno.h"
#include "idioma.h"
#include "json.h"
#include "red.h"
#include "rtc/dtls.h"
#include "stream.h"
#include "ws.h"

#include <whb/log.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define T_JSON "application/json"
#define IDIOMA_TECLADO "us"
#define MAX_ANUNCIOS 8
#define MAX_PENDIENTES 8
#define ESPERA_OFERTA_MS 30000
#define PEER_INFO_MS 10000 // sin oferta en este tiempo se manda peer_info v2 (como OpenNOW-Vita)
#define LATIDO_MS 5000

// Cuando deja de llegar el video. No se reconecta: al volver a firmar, NVIDIA quita al jugador de antes y
// cierra la sesion 180 s despues, con el mismo nombre o con otro (consola, 10 dic 2026, 5 de 5; ver NOTAS.md). Si el
// corte es corto, el video vuelve solo por la misma conexion; si no, la partida se termina.
#define SIN_VIDEO_MS 12000           // jugando sin cuadros y sin senalizacion: se perdio la conexion
#define ESPERA_VUELTA_MS 20000       // con la senalizacion abierta, lo que se espera a que el video vuelva solo
                                     // (NVIDIA la cierra unos 16 s despues de dejar de oir a la consola)
#define AVISO_ESPERA_MS 3000         // desde aqui sin video se anota que se espera (la pantalla lo dice a los 3 s)
#define GRACIA_FIN_MS 1500           // la conexion se perdio: se espera un BYE o exitMessage antes de terminar
#define LIMITE_GRATIS_S 3600         // la sesion de la cuenta gratis
#define MARGEN_LIMITE_S 120          // si GeForce NOW cierra desde 2 min antes del limite, fue por el tiempo

// ---------------------------------------------------------------- utilidades

static char *armar(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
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

static void uuid(char d[40])
{
   uint8_t b[16];
   rtc_azar(b, sizeof(b));
   b[6] = (uint8_t)((b[6] & 0x0F) | 0x40);
   b[8] = (uint8_t)((b[8] & 0x3F) | 0x80);
   snprintf(d, 40, "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x", b[0], b[1], b[2], b[3], b[4],
            b[5], b[6], b[7], b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]);
}

// CloudMatch manda algunos campos como texto, como numero o como lista de uno (OpenNOW-Vita, FlexibleString).
static void flex(const Json *v, char *d, size_t n)
{
   if (v && v->tipo == JSON_LISTA) {
      v = v->hijo;
   }
   if (v && v->tipo == JSON_TEXTO && v->texto) {
      snprintf(d, n, "%s", v->texto);
   } else if (v && v->tipo == JSON_NUMERO) {
      snprintf(d, n, "%.0f", v->numero);
   } else if (n) {
      d[0] = 0;
   }
}

// El estado de la sesion: numero o nombre (OpenNOW-Vita, FlexibleStatus). 0 fila, 1 preparando, 2 lista,
// 3 transmitiendo, 4 y 5 en pausa (se corto la conexion; segun Kasumi), 6 reanudandose, 7 o mas terminada, -1 no se
// sabe. (OpenNOW-Vita toma el 4 por cerrada: antes de jugar se trata asi.)
static int estado_sesion(const Json *v)
{
   if (!v) {
      return -1;
   }
   if (v->tipo == JSON_NUMERO) {
      return (int)v->numero;
   }
   if (v->tipo != JSON_TEXTO || !v->texto) {
      return -1;
   }
   char s[48];
   snprintf(s, sizeof(s), "%s", v->texto);
   for (char *c = s; *c; c++) {
      *c = (char)tolower((unsigned char)*c);
   }
   if (isdigit((unsigned char)s[0]) || (s[0] == '-' && isdigit((unsigned char)s[1]))) {
      return atoi(s);
   }
   static const char *const uno[] = {"provisioning", "initializing", "setup", "setting_up", "launching",
                                     "launching_game"};
   if (strcmp(s, "queued") == 0) {
      return 0;
   }
   for (unsigned i = 0; i < sizeof(uno) / sizeof(uno[0]); i++) {
      if (strcmp(s, uno[i]) == 0) {
         return 1;
      }
   }
   if (!strcmp(s, "active") || !strcmp(s, "ready")) {
      return 2;
   }
   if (!strcmp(s, "paused")) {
      return 5;
   }
   if (!strcmp(s, "resuming")) {
      return 6;
   }
   if (!strcmp(s, "streaming") || !strcmp(s, "playing") || !strcmp(s, "connected")) {
      return 3;
   }
   if (strstr(s, "fail") || strstr(s, "error") || strstr(s, "closed") || strstr(s, "terminated") ||
       strstr(s, "cancel")) {
      return 7;
   }
   return -1;
}

static int pedido_ok(const Json *j)
{
   return json_numero(json_campo(j, "requestStatus"), "statusCode", 0.0) == 1.0;
}

// "HTTP 403: statusCode 11 ... (unifiedErrorCode ...)", o por que no hubo respuesta.
static void detalle(const RedRespuesta *r, char *d, size_t n)
{
   if (r->estado == 0) {
      snprintf(d, n, T("Sin respuesta del servidor: %s"), r->error);
      return;
   }
   Json *j = json_leer(r->cuerpo);
   Json *rs = json_campo(j, "requestStatus");
   if (rs) {
      const char *sd = json_texto(rs, "statusDescription");
      if (!sd) {
         sd = json_texto(rs, "statusMessage");
      }
      char u[24];
      flex(json_campo(rs, "unifiedErrorCode"), u, sizeof(u));
      snprintf(d, n, "HTTP %ld: statusCode %.0f %s%s%s%s", r->estado, json_numero(rs, "statusCode", 0.0),
               sd ? sd : "", u[0] ? " (unifiedErrorCode " : "", u, u[0] ? ")" : "");
   } else {
      snprintf(d, n, "HTTP %ld: %.200s", r->estado, r->cuerpo && r->cuerpo[0] ? r->cuerpo : "(sin cuerpo)");
   }
   json_liberar(j);
   sin_saltos(d);
}

// ---------------------------------------------------------------- CloudMatch

static char sCliente[40]; // nv-client-id: uno nuevo por partida (como el navegador)

// Peticion a CloudMatch con los encabezados del cliente web. Si el token vencio (401), lo renueva y repite una vez.
static int cm_pedir(const char *metodo, const char *url, const char *cuerpo, RedRespuesta *r)
{
   for (int intento = 0;; intento++) {
      char *aut = armar("Authorization: GFNJWT %s", gfn_i_jwt());
      char *cid = armar("nv-client-id: %s", sCliente);
      char *dev = armar("x-device-id: %s", gfn_i_dispositivo());
      const char *cab[] = {"Accept: application/json",
                           aut,
                           "Origin: " GFN_PLAY,
                           "Referer: " GFN_PLAY "/",
                           "nv-browser-type: CHROME",
                           cid,
                           "nv-client-streamer: WEBRTC",
                           "nv-client-type: BROWSER",
                           "nv-client-version: " GFN_WEB_VERSION,
                           "nv-device-make: UNKNOWN",
                           "nv-device-model: UNKNOWN",
                           "nv-device-os: WINDOWS",
                           "nv-device-type: DESKTOP",
                           dev,
                           NULL};
      int ok = red_pedir(metodo, url, cuerpo, cuerpo ? T_JSON : NULL, cab, r);
      free(aut);
      free(cid);
      free(dev);
      if (ok == 0 && r->estado == 401 && intento == 0 && !gfn_i_dejar()) {
         WHBLogPrint("partida: CloudMatch contesto 401; renuevo el token");
         if (gfn_i_renovar() == 0) {
            red_liberar(r);
            continue;
         }
      }
      return ok;
   }
}

// Las sesiones que quedaron abiertas (otra partida que se corto, el navegador) ocupan el lugar: se cierran.
static void cerrar_viejas(const char *cm)
{
   char *url = armar("%s/v2/session", cm);
   RedRespuesta r;
   if (cm_pedir("GET", url, NULL, &r) == 0 && r.estado == 200) {
      Json *j = json_leer(r.cuerpo);
      Json *ss = json_campo(j, "sessions");
      for (int i = 0; i < json_cuantos(ss) && !gfn_i_dejar(); i++) {
         Json *s = json_elemento(ss, i);
         char sid[80];
         flex(json_campo(s, "sessionId"), sid, sizeof(sid));
         int st = estado_sesion(json_campo(s, "status"));
         if (sid[0] && st != 4 && st < 7) {
            char *u = armar("%s/v2/session/%s", cm, sid);
            RedRespuesta d;
            cm_pedir("DELETE", u, NULL, &d);
            WHBLogPrintf("partida: cerrada una sesion que seguia abierta (estado %d): HTTP %ld", st, d.estado);
            red_liberar(&d);
            free(u);
         }
      }
      json_liberar(j);
   } else {
      WHBLogPrintf("partida: no se pudo ver la lista de sesiones: HTTP %ld %s", r.estado, r.error);
   }
   red_liberar(&r);
   free(url);
}

// El cuerpo de POST /v2/session (session_body de tools/gfn_restest.py, de OpenNOW-Vita).
static char *cuerpo_sesion(const char *appId, int ancho, int alto, int fps)
{
   char sub[40];
   uuid(sub);
   char *app = comillas(appId);
   char *dev = comillas(gfn_i_dispositivo());
   char *c = armar(
      "{\"sessionRequestData\":{\"appId\":%s,\"internalTitle\":null,\"availableSupportedControllers\":[],"
      "\"networkTestSessionId\":null,\"parentSessionId\":null,\"clientIdentification\":\"GFN-PC\","
      "\"deviceHashId\":%s,\"clientVersion\":\"30.0\",\"sdkVersion\":\"1.0\",\"streamerVersion\":1,"
      "\"clientPlatformName\":\"browser\",\"clientRequestMonitorSettings\":[{\"monitorId\":0,\"positionX\":0,"
      "\"positionY\":0,\"widthInPixels\":%d,\"heightInPixels\":%d,\"framesPerSecond\":%d,\"sdrHdrMode\":0,"
      "\"displayData\":{},\"hdr10PlusGamingData\":null,\"dpi\":0}],\"useOps\":true,\"audioMode\":2,"
      "\"metaData\":[{\"key\":\"SubSessionId\",\"value\":\"%s\"},{\"key\":\"wssignaling\",\"value\":\"1\"},"
      "{\"key\":\"GSStreamerType\",\"value\":\"WebRTC\"},{\"key\":\"networkType\",\"value\":\"Unknown\"},"
      "{\"key\":\"ClientImeSupport\",\"value\":\"0\"},{\"key\":\"clientPhysicalResolution\","
      "\"value\":\"{\\\"horizontalPixels\\\":%d,\\\"verticalPixels\\\":%d}\"},"
      "{\"key\":\"surroundAudioInfo\",\"value\":\"2\"}],\"sdrHdrMode\":0,\"clientDisplayHdrCapabilities\":null,"
      "\"surroundAudioInfo\":0,\"remoteControllersBitmap\":0,\"clientTimezoneOffset\":0,\"enhancedStreamMode\":1,"
      "\"appLaunchMode\":1,\"secureRTSPSupported\":false,\"partnerCustomData\":\"\",\"accountLinked\":true,"
      "\"enablePersistingInGameSettings\":false,\"userAge\":26,\"requestedStreamingFeatures\":{\"reflex\":false,"
      "\"bitDepth\":0,\"cloudGsync\":false,\"enabledL4S\":false,\"supportedHidDevices\":0,\"profile\":0,"
      "\"fallbackToLogicalResolution\":false,\"chromaFormat\":0,\"prefilterMode\":1,\"prefilterSharpness\":50,"
      "\"prefilterNoiseReduction\":0,\"hudStreamingMode\":0}}}",
      app ? app : "\"\"", dev ? dev : "\"\"", ancho, alto, fps, sub, ancho, alto);
   free(app);
   free(dev);
   return c;
}

static int uso(const Json *c, int n)
{
   return c && json_numero(c, "usage", -1.0) == (double)n;
}

// "rtsps://host:443/..." o "wss://host/..." -> host
static void host_de_url(const char *u, char *d, size_t n)
{
   static const char *const pref[] = {"rtsps://", "rtsp://", "wss://", "https://"};
   d[0] = 0;
   for (unsigned i = 0; u && i < sizeof(pref) / sizeof(pref[0]); i++) {
      size_t l = strlen(pref[i]);
      if (strncmp(u, pref[i], l) == 0) {
         size_t h = strcspn(u + l, "/:");
         if (h > 0 && u[l] != '.') {
            snprintf(d, n, "%.*s", (int)h, u + l);
         }
         return;
      }
   }
}

static int es_de_zona(const char *h)
{
   return strstr(h, "cloudmatchbeta.nvidiagrid.net") || strstr(h, "cloudmatch.nvidiagrid.net");
}

// El servidor que toco: la ip de la conexion usage 14, si no el host de su resourcePath, si no sessionControlInfo.
// Un host que empieza con "." es el marcador vacio de la fila y no sirve.
static void servidor(const Json *s, char *d, size_t n)
{
   Json *cs = json_campo(s, "connectionInfo");
   d[0] = 0;
   for (int i = 0; i < json_cuantos(cs); i++) {
      Json *c = json_elemento(cs, i);
      if (!uso(c, 14)) {
         continue;
      }
      flex(json_campo(c, "ip"), d, n);
      if (d[0] && d[0] != '.') {
         return;
      }
      host_de_url(json_texto(c, "resourcePath"), d, n);
      if (d[0]) {
         return;
      }
   }
   flex(json_campo(json_campo(s, "sessionControlInfo"), "ip"), d, n);
   if (d[0] == '.') {
      d[0] = 0;
   }
}

// Donde va el WebSocket de la senalizacion.
static void url_senal(const Json *s, const char *ip, char *d, size_t n)
{
   Json *cs = json_campo(s, "connectionInfo");
   const Json *elegida = NULL;
   for (int i = 0; i < json_cuantos(cs) && !elegida; i++) {
      Json *c = json_elemento(cs, i);
      if (uso(c, 14) && json_campo(c, "ip")) {
         elegida = c;
      }
   }
   for (int i = 0; i < json_cuantos(cs) && !elegida; i++) {
      Json *c = json_elemento(cs, i);
      if (json_campo(c, "ip")) {
         elegida = c;
      }
   }
   const char *raw = elegida ? json_texto(elegida, "resourcePath") : NULL;
   if (!raw) {
      raw = "/nvst/";
   }
   if (strncmp(raw, "rtsps://", 8) == 0 || strncmp(raw, "rtsp://", 7) == 0) {
      WHBLogPrint("partida: CloudMatch dio un servidor rtsps (el clasico, no WebRTC): puede que no llegue la oferta");
      char h[128];
      host_de_url(raw, h, sizeof(h));
      if (h[0]) {
         snprintf(d, n, "wss://%s/nvst/", h);
      } else {
         snprintf(d, n, "wss://%s:443/nvst/", ip);
      }
   } else if (strncmp(raw, "wss://", 6) == 0 || strncmp(raw, "ws://", 5) == 0) {
      snprintf(d, n, "%s", raw);
   } else if (raw[0] == '/') {
      snprintf(d, n, "wss://%s:443%s", ip, raw);
   } else {
      snprintf(d, n, "wss://%s:443/nvst/", ip);
   }
}

// wss://host/nvst/ -> wss://host/nvst/sign_in?peer_id=...&version=3.0&peer_role=1&pairing_id=SID
static void url_sign_in(const char *senal, const char *sid, const char *peer, char *d, size_t n)
{
   char u[320];
   if (strncmp(senal, "https://", 8) == 0) {
      snprintf(u, sizeof(u), "wss://%s", senal + 8);
   } else if (strncmp(senal, "http://", 7) == 0) {
      snprintf(u, sizeof(u), "ws://%s", senal + 7);
   } else if (strncmp(senal, "wss://", 6) != 0 && strncmp(senal, "ws://", 5) != 0) {
      snprintf(u, sizeof(u), "wss://%s", senal);
   } else {
      snprintf(u, sizeof(u), "%s", senal);
   }
   u[strcspn(u, "?")] = 0;
   size_t l = strlen(u);
   if (l >= 8 && strcmp(u + l - 8, "/sign_in") == 0) {
      u[l - 7] = 0;
   }
   l = strlen(u);
   while (l > 0 && u[l - 1] == '/') {
      u[--l] = 0;
   }
   snprintf(d, n, "%s/sign_in?peer_id=%s&version=3.0&peer_role=1&pairing_id=%s", u, peer, sid);
}

// Una IP a.b.c.d, o un host cuyo primer nombre la trae con guiones (66-22-145-39.cloudmatchbeta...). "" si no.
static void ip_publica(const char *host, char *d, size_t n)
{
   unsigned a, b, c, e;
   char resto;
   d[0] = 0;
   if (!host || !*host) {
      return;
   }
   if (sscanf(host, "%u.%u.%u.%u%c", &a, &b, &c, &e, &resto) == 4 && a < 256 && b < 256 && c < 256 && e < 256) {
      snprintf(d, n, "%u.%u.%u.%u", a, b, c, e);
      return;
   }
   int k = 0;
   if (sscanf(host, "%u-%u-%u-%u%n", &a, &b, &c, &e, &k) == 4 && (host[k] == '.' || host[k] == 0) && a < 256 &&
       b < 256 && c < 256 && e < 256) {
      snprintf(d, n, "%u.%u.%u.%u", a, b, c, e);
   }
}

// La direccion de los medios si CloudMatch la da (usage 2, si no 17): va como candidato del servidor.
static int medios(const Json *s, const char *ip, char *mip, size_t n, int *puerto)
{
   Json *cs = json_campo(s, "connectionInfo");
   static const int usos[] = {2, 17};
   for (int u = 0; u < 2; u++) {
      for (int i = 0; i < json_cuantos(cs); i++) {
         Json *c = json_elemento(cs, i);
         int p = (int)json_numero(c, "port", 0.0);
         if (uso(c, usos[u]) && p > 1024 && p != 443) {
            char h[128];
            flex(json_campo(c, "ip"), h, sizeof(h));
            ip_publica(h[0] ? h : ip, mip, n);
            if (mip[0]) {
               *puerto = p;
               return 1;
            }
         }
      }
   }
   return 0;
}

// ---------------------------------------------------------------- SDP

// "0.0.0.0" en c= y en los candidatos -> la IP del servidor (la oferta de NVIDIA los trae asi). malloc.
static char *arreglar_ip(const char *sdp, const char *ip)
{
   size_t lineas = 1;
   for (const char *p = sdp; *p; p++) {
      lineas += *p == '\n';
   }
   size_t max = strlen(sdp) + lineas * 16 + 1;
   char *out = malloc(max);
   if (!out) {
      return NULL;
   }
   size_t k = 0;
   const char *p = sdp;
   while (*p) {
      size_t l = strcspn(p, "\n");
      int conSalto = p[l] == '\n';
      char linea[1024];
      snprintf(linea, sizeof(linea), "%.*s", (int)(l < sizeof(linea) - 1 ? l : sizeof(linea) - 1), p);
      p += l + (size_t)conSalto;
      if (ip[0] && strncmp(linea, "c=IN IP4 0.0.0.0", 16) == 0) {
         k += (size_t)snprintf(out + k, max - k, "c=IN IP4 %s%s", ip, linea + 16);
      } else if (ip[0] && (strncmp(linea, "a=candidate:", 12) == 0 || strncmp(linea, "candidate:", 10) == 0)) {
         // el quinto campo es la direccion
         char *campo = linea;
         for (int i = 0; i < 4 && campo; i++) {
            campo = strchr(campo, ' ');
            campo = campo ? campo + 1 : NULL;
         }
         if (campo && strncmp(campo, "0.0.0.0 ", 8) == 0) {
            k += (size_t)snprintf(out + k, max - k, "%.*s%s%s", (int)(campo - linea), linea, ip, campo + 7);
         } else {
            k += (size_t)snprintf(out + k, max - k, "%s", linea);
         }
      } else {
         k += (size_t)snprintf(out + k, max - k, "%s", linea);
      }
      if (conSalto && k + 1 < max) {
         out[k++] = '\n';
         out[k] = 0;
      }
   }
   out[k < max ? k : max - 1] = 0;
   return out;
}

static void primer_atributo(const char *sdp, const char *nombre, char *d, size_t n)
{
   char buscar[64];
   snprintf(buscar, sizeof(buscar), "a=%s:", nombre);
   d[0] = 0;
   for (const char *p = sdp; p && *p;) {
      if (strncmp(p, buscar, strlen(buscar)) == 0) {
         const char *v = p + strlen(buscar);
         snprintf(d, n, "%.*s", (int)strcspn(v, "\r\n"), v);
         return;
      }
      p = strchr(p, '\n');
      p = p ? p + 1 : NULL;
   }
}

// El bloque de parametros de NVIDIA que va junto a la respuesta (build_nvst_sdp de tools/gfn_restest.py, valores de
// OpenNOW-Vita): tamano fijo (sin cambios de resolucion: la consola no escala), NACK con cola grande y paquetes
// repartidos (pacing) para el Wi-Fi. malloc.
static char *nvst_sdp(int ancho, int alto, int fps, int kbps)
{
   int bajo = kbps * 25 / 100;
   if (bajo < 1000) {
      bajo = 1000;
   }
   if (bajo > kbps) {
      bajo = kbps;
   }
   int inicio = kbps * 75 / 100;
   if (inicio < bajo) {
      inicio = bajo;
   }
   return armar(
      "v=0\r\no=SdpTest test_id_13 14 IN IPv4 127.0.0.1\r\ns=-\r\nt=0 0\r\n"
      "a=general.icePassword:%s\r\na=general.iceUserNameFragment:%s\r\na=general.dtlsFingerprint:sha-256 %s\r\n"
      "m=video 0 RTP/AVP\r\na=msid:fbc-video-0\r\n"
      "a=vqos.fec.rateDropWindow:10\r\na=vqos.fec.minRequiredFecPackets:2\r\n"
      "a=vqos.drc.minRequiredBitrateCheckEnabled:1\r\na=vqos.fec.repairMinPercent:6\r\n"
      "a=vqos.fec.repairPercent:8\r\na=vqos.fec.repairMaxPercent:30\r\na=vqos.dynamicStreamingMode:0\r\n"
      "a=vqos.drc.enable:0\r\na=vqos.dfc.enable:0\r\na=vqos.dfc.adjustResAndFps:0\r\n"
      "a=vqos.resControl.cpmRtc.enable:0\r\na=vqos.resControl.cpmRtc.featureMask:0\r\n"
      "a=vqos.resControl.cpmRtc.minResolutionPercent:100\r\na=vqos.resControl.cpmRtc.resolutionChangeHoldonMs:999999\r\n"
      "a=vqos.drc.qpMaxResThresholdAdj:4\r\na=vqos.grc.qpMaxResThresholdAdj:4\r\na=vqos.drc.iirFilterFactor:100\r\n"
      "a=vqos.grc.enable:0\r\na=vqos.grc.maximumBitrateKbps:%d\r\n"
      "a=vqos.adjustStreamingFpsDuringOutOfFocus:1\r\na=vqos.resControl.cpmRtc.ignoreOutOfFocusWindowState:1\r\n"
      "a=vqos.resControl.perfHistory.rtcIgnoreOutOfFocusWindowState:1\r\na=video.dx9EnableNv12:1\r\n"
      "a=video.dx9EnableHdr:1\r\na=vqos.qpg.enable:1\r\na=vqos.resControl.qp.qpg.featureSetting:7\r\n"
      "a=bwe.useOwdCongestionControl:1\r\na=video.enableRtpNack:1\r\na=vqos.bw.txRxLag.minFeedbackTxDeltaMs:200\r\n"
      "a=vqos.drc.bitrateIirFilterFactor:18\r\na=video.packetSize:1140\r\na=video.rtpNackQueueLength:1024\r\n"
      "a=video.rtpNackQueueMaxPackets:512\r\na=video.rtpNackMaxPacketCount:25\r\na=packetPacing.numGroups:6\r\n"
      "a=packetPacing.minNumPacketsPerGroup:10\r\na=packetPacing.minNumPacketsFrame:10\r\n"
      "a=packetPacing.maxDelayUs:1250\r\na=video.mapRtpTimestampsToFrames:1\r\na=video.encoderCscMode:3\r\n"
      "a=video.dynamicRangeMode:0\r\na=video.bitDepth:8\r\na=video.scalingFeature1:0\r\n"
      "a=video.prefilterParams.prefilterModel:0\r\na=vqos.bllFec.enable:0\r\n"
      "a=video.clientViewportWd:%d\r\na=video.clientViewportHt:%d\r\na=video.maxFPS:%d\r\n"
      "a=video.maxNumReferenceFrames:4\r\na=video.initialBitrateKbps:%d\r\na=video.initialPeakBitrateKbps:%d\r\n"
      "a=vqos.bw.maximumBitrateKbps:%d\r\na=vqos.bw.minimumBitrateKbps:%d\r\na=vqos.bw.peakBitrateKbps:%d\r\n"
      "a=vqos.bw.serverPeakBitrateKbps:%d\r\na=vqos.bw.enableBandwidthEstimation:1\r\n"
      "a=vqos.bw.disableBitrateLimit:0\r\n"
      "m=audio 0 RTP/AVP\r\na=msid:audio\r\n"
      "m=application 0 RTP/AVP\r\na=msid:input_1\r\na=ri.partialReliableThresholdMs:300\r\n"
      "a=ri.hidDeviceMask:4294967295\r\na=ri.enablePartiallyReliableTransferGamepad:15\r\n"
      "a=ri.enablePartiallyReliableTransferHid:4294967295\r\n",
      stream_pwd(), stream_ufrag(), rtc_huella(), kbps, ancho, alto, fps, inicio, kbps, kbps, bajo, kbps, kbps);
}

// ---------------------------------------------------------------- senalizacion NVST
//
// JSON por el WebSocket: cada mensaje con "ackid" se confirma con {"ack": id}, latidos {"hb": 1}; la oferta SDP y
// los candidatos ICE llegan dentro de peer_msg.msg (otro JSON en texto).

typedef struct
{
   Ws *ws;
   char nombre[32];         // peer-NNNN
   int idLocal, idRemoto;
   int ack;                 // el ultimo ackid nuestro
   uint64_t tLatido;
   char *oferta;            // el SDP de la oferta (malloc) cuando llega
   char fin[160];           // BYE, peerRemoved... ("" = sigue)
   char ip[16];             // la IP publica del servidor (para los 0.0.0.0)
   int conStream;           // los candidatos ya pueden ir a stream_candidato
   char pend[MAX_PENDIENTES][160]; // candidatos que llegaron antes de la conexion
   int nPend, remotos;
} Senal;

static int senal_mandar(Senal *s, const char *json)
{
   if (!s->ws || ws_mandar_texto(s->ws, json) != 0) {
      return -1;
   }
   return 0;
}

static int senal_peer(Senal *s, const char *msg)
{
   char *q = comillas(msg);
   char *t = armar("{\"peer_msg\":{\"from\":%d,\"to\":%d,\"msg\":%s},\"ackid\":%d}", s->idLocal, s->idRemoto,
                   q ? q : "\"\"", ++s->ack);
   int r = t ? senal_mandar(s, t) : -1;
   free(q);
   free(t);
   return r;
}

static void senal_peer_info_v2(Senal *s)
{
   char t[320];
   snprintf(t, sizeof(t),
            "{\"ackid\":%d,\"peer_info\":{\"browser\":\"Chrome\",\"browserVersion\":\"152\",\"connected\":true,"
            "\"id\":%d,\"name\":\"%s\",\"peerRole\":1,\"resolution\":\"%dx%d\",\"version\":2}}",
            ++s->ack, s->idLocal, s->nombre, PARTIDA_ANCHO, PARTIDA_ALTO);
   senal_mandar(s, t);
}

static void senal_candidato(Senal *s, const char *cand)
{
   if (!cand || !*cand || strstr(cand, " tcp ") || strstr(cand, " TCP ")) {
      return;
   }
   char *fijo = arreglar_ip(cand, s->ip);
   const char *c = fijo ? fijo : cand;
   if (strncmp(c, "a=", 2) == 0) {
      c += 2;
   }
   WHBLogPrintf("partida: candidato del servidor: %s", c);
   s->remotos++;
   if (s->conStream) {
      stream_candidato(c);
   } else if (s->nPend < MAX_PENDIENTES) {
      snprintf(s->pend[s->nPend++], 160, "%s", c);
   }
   free(fijo);
}

static void senal_mensaje(Senal *s, const char *texto)
{
   Json *m = json_leer(texto);
   if (!m || m->tipo != JSON_OBJETO) {
      json_liberar(m);
      return;
   }
   Json *pi = json_campo(m, "peer_info");
   const char *nombre = json_texto(pi, "name");
   int propio = nombre && strcmp(nombre, s->nombre) == 0;
   if (pi && json_campo(pi, "id")) {
      int id = (int)json_numero(pi, "id", 0.0);
      if (propio) {
         s->idLocal = id;
         WHBLogPrintf("partida: la senalizacion nos dio el id %d", id);
      } else {
         s->idRemoto = id;
         WHBLogPrintf("partida: streamer: id %d '%s'", id, nombre ? nombre : "?");
      }
   }
   Json *ackid = json_campo(m, "ackid");
   if (ackid && !propio) {
      char t[48];
      snprintf(t, sizeof(t), "{\"ack\":%.0f}", ackid->numero);
      senal_mandar(s, t);
   }
   if (json_campo(m, "hb")) {
      senal_mandar(s, "{\"hb\":1}");
      json_liberar(m);
      return;
   }
   const char *error = json_texto(m, "error");
   if (error) {
      // el mensaje entero (no trae secretos), para saber de que conexion habla
      WHBLogPrintf("partida: error de la senalizacion: %.200s", texto);
      if (strcmp(error, "peerRemoved") == 0) {
         snprintf(s->fin, sizeof(s->fin), "peerRemoved");
      }
   }
   Json *pm = json_campo(m, "peer_msg");
   if (pm) {
      if (json_campo(pm, "from")) {
         s->idRemoto = (int)json_numero(pm, "from", 1.0);
      }
      const char *msg = json_texto(pm, "msg");
      if (msg) {
         const char *p = msg;
         while (*p == ' ') {
            p++;
         }
         if (strncmp(p, "BYE", 3) == 0) {
            snprintf(s->fin, sizeof(s->fin), T("el servidor dijo BYE"));
         } else {
            Json *in = json_leer(msg);
            const char *tipo = json_texto(in, "type");
            if (tipo && strcmp(tipo, "offer") == 0 && !s->oferta && json_texto(in, "sdp")) {
               s->oferta = strdup(json_texto(in, "sdp"));
               WHBLogPrintf("partida: llego la oferta (%d bytes%s)", (int)strlen(s->oferta),
                            json_texto(in, "nvstSdp") ? ", con nvstSdp" : "");
            } else if (json_texto(in, "candidate")) {
               senal_candidato(s, json_texto(in, "candidate"));
            } else {
               WHBLogPrintf("partida: peer_msg: %.200s", msg);
            }
            json_liberar(in);
         }
      }
   }
   json_liberar(m);
}

// Atiende la senalizacion hasta esperaMs (y el latido). -1 si el WebSocket se cerro (s->ws queda NULL).
static int senal_atender(Senal *s, int esperaMs)
{
   if (!s->ws) {
      gfn_i_esperar((uint32_t)esperaMs);
      return -1;
   }
   uint64_t ahora = gfn_ahora_ms();
   if (ahora - s->tLatido >= LATIDO_MS) {
      s->tLatido = ahora;
      senal_mandar(s, "{\"hb\":1}");
   }
   const char *msg;
   int largo, binario;
   int r = ws_recibir(s->ws, esperaMs, &msg, &largo, &binario);
   if (r < 0) {
      WHBLogPrintf("partida: la senalizacion se cerro: %s", ws_motivo(s->ws));
      if (!s->fin[0]) {
         snprintf(s->fin, sizeof(s->fin), "%s", ws_motivo(s->ws));
      }
      ws_cerrar(s->ws);
      s->ws = NULL;
      return -1;
   }
   if (r == 1 && !binario) {
      senal_mensaje(s, msg);
   }
   return 0;
}

// ---------------------------------------------------------------- la partida

static Senal sSenal;

static char sRespuesta[16384];

// Espera a que CloudMatch tenga servidor (fila, anuncios, actualizaciones del juego). 0 = listo (en *sesion el JSON
// completo, que hay que liberar), 1 = fin ya puesto, -1 = el usuario la dejo. *anuncios = 1 si hubo anuncios (la
// cuenta gratis).
static int esperar_servidor(const char *sid, const char *base, Json **sesion, int *anuncios)
{
   uint64_t t0 = gfn_ahora_ms();
   *anuncios = 0;
   int errores = 0, ultimaFila = -1, ultimoPaso = -1;
   char contestados[MAX_ANUNCIOS][64];
   int nContestados = 0;
   char ultimaLinea[200] = "";
   *sesion = NULL;
   for (;;) {
      if (gfn_i_dejar()) {
         return -1;
      }
      char *url = armar("%s/v2/session/%s", base, sid);
      RedRespuesta r;
      cm_pedir("GET", url, NULL, &r);
      free(url);
      if (r.estado == 0 || r.estado == 408 || r.estado >= 500) {
         if (r.cuerpo && strstr(r.cuerpo, "APP_PATCHING")) {
            gfn_i_paso("El juego se está actualizando en el servidor...");
            errores = 0;
         } else if (++errores > 12) {
            char d[320];
            detalle(&r, d, sizeof(d));
            red_liberar(&r);
            if (!gfn_i_dejar()) {
               gfn_i_fin("GeForce NOW no dio un servidor", d);
               return 1;
            }
            return -1;
         }
         red_liberar(&r);
         int espera = 2000 << (errores < 3 ? errores : 3);
         if (gfn_i_esperar((uint32_t)(espera > 15000 ? 15000 : espera))) {
            return -1;
         }
         continue;
      }
      errores = 0;
      Json *j = json_leer(r.cuerpo);
      if (r.estado != 200 || !pedido_ok(j)) {
         char d[320];
         detalle(&r, d, sizeof(d));
         json_liberar(j);
         red_liberar(&r);
         gfn_i_fin("GeForce NOW no dio un servidor", d);
         return 1;
      }
      red_liberar(&r);
      Json *s = json_campo(j, "session");
      // anuncios de la fila: se contestan como el cliente web cuando no puede mostrarlos (Kasumi / OpenNOW-Vita)
      Json *ads = json_campo(s, "sessionAds");
      if (!ads) {
         ads = json_campo(s, "ads");
      }
      if (json_verdad(s, "sessionAdsRequired") || json_cuantos(ads) > 0) {
         *anuncios = 1;
      }
      for (int i = 0; i < json_cuantos(ads); i++) {
         char id[64];
         flex(json_campo(json_elemento(ads, i), "adId"), id, sizeof(id));
         int ya = !id[0];
         for (int k = 0; k < nContestados && !ya; k++) {
            ya = strcmp(contestados[k], id) == 0;
         }
         if (ya) {
            continue;
         }
         char *q = comillas(id);
         char *cuerpo = armar("{\"action\":6,\"adUpdates\":[{\"adId\":%s,\"adAction\":5,\"clientTimestamp\":%llu,"
                              "\"cancelReason\":\"FAILED_TO_REQUEST_ADS\",\"watchedTimeInMs\":0,\"pausedTimeInMs\":0,"
                              "\"adDurationInMs\":0}]}",
                              q ? q : "\"\"", (unsigned long long)(gfn_ahora_ms() / 1000));
         char *u = armar("%s/v2/session/%s", base, sid);
         RedRespuesta a;
         cm_pedir("PUT", u, cuerpo, &a);
         WHBLogPrintf("partida: anuncio contestado 'no se pudo mostrar': HTTP %ld", a.estado);
         if (a.estado >= 200 && a.estado < 300 && nContestados < MAX_ANUNCIOS) {
            snprintf(contestados[nContestados++], 64, "%s", id);
         }
         red_liberar(&a);
         free(u);
         free(cuerpo);
         free(q);
      }
      Json *seat = json_campo(s, "seatSetupInfo");
      int lugar = (int)json_numero(seat, "queuePosition", json_numero(s, "queuePosition", -1.0));
      int paso = (int)json_numero(seat, "seatSetupStep", -1.0);
      int st = estado_sesion(json_campo(s, "status"));
      char linea[200];
      snprintf(linea, sizeof(linea), "estado %d, lugar %d, espera %.0f, paso %d%s", st, lugar,
               json_numero(seat, "seatSetupEta", -1.0), paso, json_verdad(s, "sessionAdsRequired") ? ", anuncios" : "");
      if (strcmp(linea, ultimaLinea) != 0) {
         WHBLogPrintf("partida: %s (%llu s)", linea, (unsigned long long)((gfn_ahora_ms() - t0) / 1000));
         snprintf(ultimaLinea, sizeof(ultimaLinea), "%s", linea);
      }
      if (st == 2 || st == 3) {
         *sesion = j;
         return 0;
      }
      if (st >= 7 || st == 4) {
         char d[320];
         Json *rs = json_campo(j, "requestStatus");
         snprintf(d, sizeof(d), "statusCode %.0f %s", json_numero(rs, "statusCode", 0.0),
                  json_texto(rs, "statusDescription") ? json_texto(rs, "statusDescription") : "");
         json_liberar(j);
         gfn_i_fin("GeForce NOW cerró la sesión", d);
         return 1;
      }
      json_liberar(j);
      // NVIDIA usa queuePosition tambien para las etapas de preparacion: solo en el paso 1 es la fila (Kasumi)
      int fila = paso == 1 && lugar > 0 ? lugar : 0;
      if (fila != ultimaFila || (fila == 0 && ultimoPaso != paso)) {
         gfn_i_fila(fila);
         gfn_i_paso(fila ? "En la fila..." : "Preparando el servidor...");
         ultimaFila = fila;
         ultimoPaso = paso;
      }
      if (gfn_i_esperar(2000)) {
         return -1;
      }
   }
}

// ---------------------------------------------------------------- conectar y jugar

enum
{
   P_DEJADA,    // el usuario la dejo (o se sale de la app)
   P_FIN,       // termino: gfn_i_fin ya se llamo
   P_CONECTADA, // conectar: la conexion arranco
};

// Lo que hace falta para conectarse a la sesion
typedef struct
{
   char idioma[16];  // es_MX
   char sid[80];
   char base[200];   // quien contesta por la sesion (el servidor asignado, o CloudMatch)
   char real[128];   // el servidor del juego
   char senal[300];  // la URL de la senalizacion
   char mip[16];     // la direccion de medios que da CloudMatch (si la da)
   int mpuerto, hayMedios;
   int ancho, alto, fps, kbps, twcc;
   int jugando;      // ya hubo video en esta partida
   uint64_t desdeMs; // cuando se dio el servidor (gfn_ahora_ms)
   int limiteS;      // lo que dura la sesion (cuenta gratis: LIMITE_GRATIS_S); 0 = no se sabe
} Partida;

static Partida sP;

#ifdef GFN_PRUEBA_PC
// en la PC la prueba puede acortar la hora de la cuenta gratis
static int limite_gratis(void)
{
   const char *e = getenv("UFORCE_LIMITE_S");
   return e && atoi(e) > 0 ? atoi(e) : LIMITE_GRATIS_S;
}
// y lo que se espera a que el video vuelva solo
static uint32_t espera_vuelta(void)
{
   const char *e = getenv("UFORCE_ESPERA_VUELTA_MS");
   return e && atoi(e) > 0 ? (uint32_t)atoi(e) : ESPERA_VUELTA_MS;
}
#else
#define limite_gratis() LIMITE_GRATIS_S
#define espera_vuelta() ESPERA_VUELTA_MS
#endif

// La senalizacion, la IP publica y la direccion de medios del servidor, de la sesion de CloudMatch.
static void leer_servidor(Partida *p, const Json *s)
{
   char real[128];
   servidor(s, real, sizeof(real));
   if (real[0]) {
      snprintf(p->real, sizeof(p->real), "%s", real);
   }
   url_senal(s, p->real, p->senal, sizeof(p->senal));
   ip_publica(p->real, sSenal.ip, sizeof(sSenal.ip));
   p->mip[0] = 0;
   p->mpuerto = 0;
   p->hayMedios = medios(s, p->real, p->mip, sizeof(p->mip), &p->mpuerto);
}

// Los nombres de los campos de la sesion (sin sus valores), una vez: para ir conociendo lo que manda CloudMatch.
static void anotar_campos(const Json *s)
{
   char l[700];
   int k = 0;
   for (const Json *c = s && s->tipo == JSON_OBJETO ? s->hijo : NULL; c && k < (int)sizeof(l) - 48; c = c->sig) {
      k += snprintf(l + k, sizeof(l) - (size_t)k, "%s%.40s", k ? " " : "", c->clave ? c->clave : "?");
   }
   WHBLogPrintf("partida: campos de la sesion: %s", k ? l : "(ninguno)");
   // los que pueden decir cuanto dura la sesion y cuando avisa que no hay actividad (consola, 10 dic 2026)
   char r[440];
   json_resumen(json_campo(s, "sessionControlInfo"), NULL, r, sizeof(r));
   WHBLogPrintf("partida: sessionControlInfo: %s", r[0] ? r : "(vacio)");
   WHBLogPrintf("partida: userIdleWarningTimeoutInMs %.0f", json_numero(s, "userIdleWarningTimeoutInMs", -1.0));
}

// Firma en la senalizacion, espera la oferta, contesta y arranca la conexion. P_CONECTADA, P_DEJADA o P_FIN (ya
// puesto).
static int conectar(Partida *p)
{
   free(sSenal.oferta);
   sSenal.oferta = NULL;
   sSenal.fin[0] = 0;
   sSenal.idLocal = 0;
   sSenal.idRemoto = 1;
   sSenal.conStream = 0;
   sSenal.nPend = sSenal.remotos = 0;
   uint32_t az;
   rtc_azar(&az, sizeof(az));
   snprintf(sSenal.nombre, sizeof(sSenal.nombre), "peer-%u", (unsigned)az);
   char signIn[512];
   url_sign_in(p->senal, p->sid, sSenal.nombre, signIn, sizeof(signIn));
   gfn_i_paso("Conectando con el servidor del juego...");
   char *proto = armar("Sec-WebSocket-Protocol: x-nv-sessionid.%s", p->sid);
   const char *cab[] = {proto, "Origin: " GFN_PLAY, "User-Agent: " RED_AGENTE, NULL};
   char err[160];
   sSenal.ws = ws_abrir(signIn, cab, err, sizeof(err));
   free(proto);
   if (!sSenal.ws) {
      if (gfn_i_dejar()) {
         return P_DEJADA;
      }
      gfn_i_fin("No se pudo conectar con el servidor del juego", err);
      return P_FIN;
   }
   sSenal.tLatido = gfn_ahora_ms();
   WHBLogPrintf("partida: senalizacion abierta (IP del servidor %s)", sSenal.ip[0] ? sSenal.ip : "?");

   // ---- la oferta
   gfn_i_paso("Esperando la oferta de video...");
   uint64_t desde = gfn_ahora_ms();
   int pedida = 0;
   while (!sSenal.oferta && !sSenal.fin[0] && !gfn_i_dejar()) {
      uint64_t t = gfn_ahora_ms() - desde;
      if (t > ESPERA_OFERTA_MS) {
         break;
      }
      if (t > PEER_INFO_MS && !pedida) {
         pedida = 1;
         WHBLogPrint("partida: 10 s sin oferta: mando peer_info v2");
         senal_peer_info_v2(&sSenal);
      }
      if (senal_atender(&sSenal, 50) < 0) {
         break;
      }
   }
   if (gfn_i_dejar()) {
      return P_DEJADA;
   }
   if (!sSenal.oferta) {
      gfn_i_fin("El servidor no mandó la oferta de video", sSenal.fin[0] ? sSenal.fin : T("No llegó en 30 s."));
      return P_FIN;
   }

   // ---- la respuesta
   gfn_i_paso("Conectando el video...");
   char *oferta = arreglar_ip(sSenal.oferta, sSenal.ip);
   PcOpciones op = {p->kbps, p->twcc};
   int ok = oferta && stream_crear(oferta, &op, sRespuesta, sizeof(sRespuesta)) == 0;
   char mid0[32];
   primer_atributo(oferta ? oferta : "", "mid", mid0, sizeof(mid0));
   free(oferta);
   if (!ok) {
      gfn_i_fin("No se pudo preparar la conexión de video",
                "No se pudo abrir el puerto UDP de la consola o la oferta no trae video H.264 (ver el registro).");
      return P_FIN;
   }
   if (!mid0[0]) {
      snprintf(mid0, sizeof(mid0), "0");
   }
   char *nvst = nvst_sdp(p->ancho, p->alto, p->fps, p->kbps);
   char *qs = comillas(sRespuesta);
   char *qn = comillas(nvst ? nvst : "");
   char *resp = armar("{\"type\":\"answer\",\"sdp\":%s,\"nvstSdp\":%s}", qs ? qs : "\"\"", qn ? qn : "\"\"");
   int env = resp ? senal_peer(&sSenal, resp) : -1;
   free(nvst);
   free(qs);
   free(qn);
   free(resp);
   if (env != 0) {
      gfn_i_fin("No se pudo conectar con el servidor del juego", T("No se pudo mandar la respuesta SDP."));
      return P_FIN;
   }
   char lineas[4][160];
   int nc = stream_candidatos(lineas, 4);
   for (int i = 0; i < nc; i++) {
      char *qc = comillas(lineas[i]);
      char *c = armar("{\"candidate\":%s,\"sdpMid\":\"%s\",\"sdpMLineIndex\":0,\"usernameFragment\":\"%s\"}",
                      qc ? qc : "\"\"", mid0, stream_ufrag());
      if (c) {
         senal_peer(&sSenal, c);
      }
      WHBLogPrintf("partida: candidato propio %s", lineas[i]);
      free(c);
      free(qc);
   }
   // los candidatos que ya llegaron, y la direccion de medios de CloudMatch si la dio
   for (int i = 0; i < sSenal.nPend; i++) {
      stream_candidato(sSenal.pend[i]);
   }
   sSenal.nPend = 0;
   if (p->hayMedios) {
      char c[160];
      snprintf(c, sizeof(c), "candidate:1 1 UDP 2122260223 %s %d typ host", p->mip, p->mpuerto);
      WHBLogPrintf("partida: candidato de CloudMatch (medios) %s:%d", p->mip, p->mpuerto);
      stream_candidato(c);
   }
   if (stream_arrancar() != 0) {
      gfn_i_fin("No se pudo empezar la transmisión", "No se pudo crear el hilo de la conexión.");
      return P_FIN;
   }
   sSenal.conStream = 1;
   return P_CONECTADA;
}

// Juega hasta que el usuario deja (P_DEJADA) o la partida termina (P_FIN, ya avisado): la termino el servidor (BYE,
// peerRemoved o exitMessage) o se perdio la conexion (se corto, o el video no volvio).
static int jugar(Partida *p)
{
   int avisoSinCandidato = 0, avisoEspera = 0;
   uint32_t hueco = 0; // el rato mas largo sin video desde la ultima vez que llego
   uint64_t inicio = gfn_ahora_ms(), videoDesde = 0, perdidaDesde = 0;
   char motivo[200] = "";
   for (;;) {
      if (gfn_i_dejar()) {
         return P_DEJADA;
      }
      senal_atender(&sSenal, 50);
      uint64_t ahora = gfn_ahora_ms();
      char m[160];
      StEstado st = stream_estado(m, sizeof(m));
      StSalud sa;
      stream_salud(&sa);
      if (st == ST_JUGANDO && !videoDesde) {
         videoDesde = ahora;
         p->jugando = 1;
         gfn_i_jugando();
         WHBLogPrintf("partida: llego el video (%.1f s despues de la respuesta)", (double)(ahora - inicio) / 1000.0);
      }
      if (sSenal.fin[0] && (strcmp(sSenal.fin, "peerRemoved") == 0 || strstr(sSenal.fin, "BYE"))) {
         gfn_i_fin(p->jugando ? "Terminó la partida" : "No se pudo conectar el video", sSenal.fin);
         return P_FIN;
      }
      // Sin video: un corte corto del Wi-Fi no tumba la senalizacion y la conexion puede volver sola (la app sigue
      // mandando el consentimiento de ICE cada 2 s y PLI cada 300 ms); mientras, la pantalla dice que se espera.
      // NVIDIA cierra la senalizacion unos 16 s despues de dejar de oir a la consola (10 dic 2026, 16:54): entonces
      // ya no vuelve.
      uint32_t limite = sSenal.ws ? espera_vuelta() : SIN_VIDEO_MS;
      if (videoDesde) {
         if (sa.sinVideoMs > hueco) {
            hueco = sa.sinVideoMs;
         }
         if (sa.sinVideoMs < 1000) {
            if (hueco >= AVISO_ESPERA_MS) {
               WHBLogPrintf("partida: el video volvio solo tras %u s sin video", (unsigned)(hueco / 1000));
            }
            hueco = 0;
            avisoEspera = 0;
         } else if (sa.sinVideoMs >= AVISO_ESPERA_MS && !avisoEspera) {
            avisoEspera = 1;
            WHBLogPrintf("partida: %u s sin video: se espera hasta %u s a que vuelva por la misma conexion%s",
                         (unsigned)(AVISO_ESPERA_MS / 1000), (unsigned)(limite / 1000),
                         sSenal.ws ? "" : " (la senalizacion ya se cerro)");
         }
      }
      int perdida = st == ST_TERMINO || (p->jugando && sa.sinVideoMs > limite);
      if (!perdida) {
         perdidaDesde = 0;
      } else {
         if (!perdidaDesde) {
            perdidaDesde = ahora;
            if (st == ST_TERMINO) {
               snprintf(motivo, sizeof(motivo), "%s", m);
            } else {
               snprintf(motivo, sizeof(motivo), T("Se perdió la conexión: no llegó video en %u s."),
                        (unsigned)(sa.sinVideoMs / 1000));
            }
            WHBLogPrintf("partida: la conexion se perdio (%s); se espera un BYE %d ms", motivo, GRACIA_FIN_MS);
         }
         // un momento para que llegue el BYE o el exitMessage, si el que corto fue el servidor
         if (sa.finServidor) {
            // la cuenta gratis termina justo a la hora (consola, 10 dic 2026: exitMessage a los 3604 s)
            uint32_t s = (uint32_t)((gfn_ahora_ms() - p->desdeMs) / 1000);
            WHBLogPrintf("partida: GeForce NOW cerro la sesion a los %u s de darse el servidor", (unsigned)s);
            if (p->limiteS > 0 && s + MARGEN_LIMITE_S >= (uint32_t)p->limiteS) {
               gfn_i_fin("Terminó la partida", "Se acabó la hora de juego de la cuenta gratis.");
            } else {
               gfn_i_fin("Terminó la partida", "GeForce NOW terminó la sesión.");
            }
            return P_FIN;
         }
         if (ahora - perdidaDesde >= GRACIA_FIN_MS) {
            if (!p->jugando) {
               gfn_i_fin("No se pudo conectar el video", motivo);
               return P_FIN;
            }
            WHBLogPrint("partida: no se reconecta (NVIDIA cerraria la sesion 180 s despues): se termina la partida");
            gfn_i_fin("Terminó la partida", motivo);
            return P_FIN;
         }
      }
      if (!p->jugando && !sSenal.remotos && !p->hayMedios && !avisoSinCandidato && ahora - inicio > 5000) {
         avisoSinCandidato = 1;
         WHBLogPrint("partida: 5 s sin candidatos del servidor");
      }
   }
}

int partida_jugar(const char *appId, const char *nombre)
{
   Partida *p = &sP;
   memset(p, 0, sizeof(*p));
   memset(&sSenal, 0, sizeof(sSenal));
   p->ancho = PARTIDA_ANCHO;
   p->alto = PARTIDA_ALTO;
   p->fps = PARTIDA_FPS;
   p->kbps = ajustes_kbps(PARTIDA_KBPS);
   p->twcc = ajustes_twcc(1);
   int res = 0;
   Json *sesion = NULL;
   if (rtc_iniciar() < 0) {
      gfn_i_fin("No se pudo pedir un servidor", "No se pudo preparar el generador aleatorio.");
      return 1;
   }
   uuid(sCliente);
   const char *cm = gfn_i_cloudmatch();
   snprintf(p->base, sizeof(p->base), "%s", cm);
   WHBLogPrintf("partida: %s (appId %s), %dx%d a %d fps, tope %d kbps, transport-cc %s", nombre, appId, p->ancho,
                p->alto, p->fps, p->kbps, p->twcc ? "si" : "no");

   // ---- crear la sesion
   gfn_i_paso("Pidiendo un servidor a GeForce NOW...");
   cerrar_viejas(cm);
   snprintf(p->idioma, sizeof(p->idioma), "%s", idioma_locale());
   for (char *c = p->idioma; *c; c++) {
      if (*c == '-') {
         *c = '_'; // "es-MX" -> "es_MX"
      }
   }
   char *url = armar("%s/v2/session?keyboardLayout=%s&languageCode=%s", cm, IDIOMA_TECLADO, p->idioma);
   char *cuerpo = cuerpo_sesion(appId, p->ancho, p->alto, p->fps);
   RedRespuesta r;
   Json *j = NULL;
   for (int i = 0; i < 6 && !gfn_i_dejar(); i++) {
      cm_pedir("POST", url, cuerpo, &r);
      if (r.estado == 0 || r.estado == 408 || r.estado == 425 || r.estado == 429 || r.estado >= 500) {
         WHBLogPrintf("partida: CloudMatch contesto HTTP %ld al crear; reintento en %d s", r.estado, 2 << i);
         if (i < 5) {
            red_liberar(&r);
            gfn_i_esperar((uint32_t)(2000 << i));
            continue;
         }
      }
      break;
   }
   free(url);
   free(cuerpo);
   if (gfn_i_dejar()) {
      red_liberar(&r);
      return 0;
   }
   j = json_leer(r.cuerpo);
   if (r.estado == 200 && pedido_ok(j)) {
      flex(json_campo(json_campo(j, "session"), "sessionId"), p->sid, sizeof(p->sid));
   }
   if (!p->sid[0]) {
      char d[320];
      detalle(&r, d, sizeof(d));
      red_liberar(&r);
      json_liberar(j);
      gfn_i_fin("No se pudo pedir un servidor", d);
      return 1;
   }
   red_liberar(&r);
   json_liberar(j);
   WHBLogPrintf("partida: sesion creada (%.8s...)", p->sid);

   // ---- la fila
   int anuncios = 0;
   int e = esperar_servidor(p->sid, p->base, &sesion, &anuncios);
   if (e != 0) {
      res = e > 0;
      goto cerrar;
   }
   // el tiempo de la sesion corre desde aqui. Con anuncios es la cuenta gratis: una hora (consola, 10 dic 2026:
   // GeForce NOW la cerro a los 3604 s)
   p->desdeMs = gfn_ahora_ms();
   p->limiteS = anuncios ? limite_gratis() : 0;
   gfn_i_sesion(p->limiteS);
   WHBLogPrintf("partida: %s", anuncios ? "hubo anuncios: cuenta gratis, la sesion dura 60 min"
                                        : "sin anuncios: no se sabe cuanto dura la sesion");
   {
      Json *s = json_campo(sesion, "session");
      anotar_campos(s);
      char real[128];
      servidor(s, real, sizeof(real));
      if (real[0] && es_de_zona(p->base) && !es_de_zona(real)) {
         // el servidor asignado tambien contesta por la sesion: se le pregunta a el desde aqui
         char *u = armar("https://%s/v2/session/%s", real, p->sid);
         RedRespuesta r2;
         cm_pedir("GET", u, NULL, &r2);
         Json *j2 = json_leer(r2.cuerpo);
         if (r2.estado == 200 && pedido_ok(j2)) {
            json_liberar(sesion);
            sesion = j2;
            j2 = NULL;
            s = json_campo(sesion, "session");
            snprintf(p->base, sizeof(p->base), "https://%s", real);
         }
         json_liberar(j2);
         red_liberar(&r2);
         free(u);
      }
      snprintf(p->real, sizeof(p->real), "%s", real);
      Json *mon = json_elemento(json_campo(s, "monitorSettings"), 0);
      Json *lab = json_campo(s, "customHumanReadableLabels");
      char zona[64];
      snprintf(zona, sizeof(zona), "%s%s%s", json_texto(lab, "zone") ? json_texto(lab, "zone") : "",
               json_texto(lab, "zone") && json_texto(lab, "metroRegion") ? ", " : "",
               json_texto(lab, "metroRegion") ? json_texto(lab, "metroRegion") : "");
      gfn_i_lugar(zona);
      WHBLogPrintf("partida: servidor listo: %.0fx%.0f a %.0f fps, %s, gpu %s", json_numero(mon, "widthInPixels", 0),
                   json_numero(mon, "heightInPixels", 0), json_numero(mon, "framesPerSecond", 0), zona,
                   json_texto(s, "gpuType") ? json_texto(s, "gpuType") : "?");
      leer_servidor(p, s);
   }
   json_liberar(sesion);
   sesion = NULL;

   // ---- jugar
   {
      int rc = conectar(p);
      if (rc == P_CONECTADA) {
         rc = jugar(p);
      }
      if (rc == P_DEJADA && p->jugando) {
         gfn_i_paso("Cerrando la partida...");
      }
      res = rc == P_FIN;
   }

cerrar:
   stream_terminar();
   ws_cerrar(sSenal.ws);
   sSenal.ws = NULL;
   free(sSenal.oferta);
   sSenal.oferta = NULL;
   json_liberar(sesion);
   if (p->sid[0]) {
      // primero a quien tiene la sesion; si no la conoce, a CloudMatch
      const char *bases[2] = {p->base, cm};
      for (int i = 0; i < 2; i++) {
         if (i == 1 && strcmp(p->base, cm) == 0) {
            break;
         }
         char *u = armar("%s/v2/session/%s", bases[i], p->sid);
         RedRespuesta d;
         cm_pedir("DELETE", u, NULL, &d);
         free(u);
         WHBLogPrintf("partida: sesion cerrada (HTTP %ld)", d.estado);
         int listo = (d.estado >= 200 && d.estado < 300) || d.estado == 404;
         red_liberar(&d);
         if (listo) {
            break;
         }
      }
   }
   return res;
}
