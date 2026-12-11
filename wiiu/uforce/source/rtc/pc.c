#include "pc.h"

#include "bytes.h"
#include "dtls.h"
#include "jitter.h"
#include "plat.h"
#include "sctp.h"
#include "srtp.h"
#include "stun.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#define MAX_REMOTOS 16
#define MAX_TRANS 32
#define MAX_CANALES 8
#define PUERTO_SCTP 5000
#define PT_VIDEO 102
#define PT_AUDIO 111
#define PRIORIDAD_REFLEJO 1862270975u // tipo peer-reflexive (110), la que va en las comprobaciones
#define URI_TWCC "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"
#define TWCC_VENTANA 4096 // numeros de transport-cc que se recuerdan (a 8 Mbps llegan ~900 paquetes por segundo)
#define TWCC_MAX 400      // paquetes por retroalimentacion
#define TWCC_CADA_MS 50   // como el navegador con mucho video (cada 50 a 250 ms)
// Entre pedidos de cuadro clave (PLI) mientras no llega. Antes 1000: tras un corte del Wi-Fi la imagen seguia
// detenida casi un segundo con los cuadros ya llegando (consola, 10 dic 2026: se tiraron 46 a 67 cuadros por corte
// esperando el IDR). El navegador pide cada 200 ms; 300 deja que un IDR grande llegue antes de pedir otro.
#define PLI_CADA_MS 300

int pc_prueba_perdida;

typedef struct
{
   PlatDir dir;
   uint32_t prioridad;
   int exito, intentos;
   uint64_t ultimo;
} Remoto;

typedef struct
{
   uint8_t tid[12];
   int remoto, tipo, usado; // tipo: 0 comprobacion, 1 nominacion, 2 consentimiento
   uint64_t cuando;
} Trans;

typedef struct
{
   char etiqueta[40], protocolo[32];
   uint16_t sid;
   uint8_t tipo;
   uint32_t param;
   int confirmado;
} Canal;

// transport-cc: cuando llego cada paquete (por su numero de transport-cc, sin vuelta), para contarselo al servidor
typedef struct
{
   int64_t llegada[TWCC_VENTANA]; // plat_us() de la llegada; 0 = no llego
   int64_t maxSeq;                // el mayor numero que llego; -1 = ninguno todavia
   int64_t base;                  // el siguiente por reportar
   uint8_t cuenta;                // "feedback packet count"
   uint64_t tUltimo;
   uint8_t buf[1300];
} Twcc;

struct Pc
{
   PcEventos ev;
   Canal canales[MAX_CANALES];
   int nCanales;
   int sock;
   uint32_t ipLocal;
   uint16_t puertoLocal;
   int tieneSrflx;
   uint32_t ipPublica;
   uint16_t puertoPublico;
   char ufrag[16], pwd[40];
   char ufragRemoto[128], pwdRemoto[256], huellaRemota[128];
   int iceLite, videoRechazado, ptVideoRespuesta;
   uint64_t desempate;
   Remoto rem[MAX_REMOTOS];
   int nRem;
   Trans trans[MAX_TRANS];
   int sigTrans;
   int elegido, nominado, sigRem, intentosNom;
   uint64_t tCheck, tNom;
   PcEstado estado;
   uint64_t tEstado, tInicio;
   Dtls *dtls;
   Sctp *sctp;
   Srtp entrada, salida;
   int srtpListo;
   Jitter *jitter;
   int ptVideo, ptAudio, ptRtx; // ptRtx: los reenvios del video (RFC 4588); -1 = no se negocio
   int extTwcc;                 // id de la extension transport-cc en el RTP (0 = no se negocio)
   Twcc *tw;
   uint32_t ssrcVideo, ssrcAudio, miSsrc;
   uint32_t lsr;
   uint64_t tLsr, tRr, tConsent, tUltimoConsent, tPli;
   int pedirClave, avisoConsent;
   uint64_t cortadoHasta; // prueba: hasta cuando no se manda ni se recibe nada (pc_simular_corte); 0 = no
   char motivo[128]; // por que fallo o se cerro
   uint32_t tasaBps, azar;
   PcEstad estad;
   uint8_t buf[2048];
   uint8_t rtcp[256];
};

// ---- utilidades ----

const char *pc_estado_texto(PcEstado e)
{
   static const char *t[] = {"nueva", "ICE", "DTLS", "SCTP", "lista", "fallo", "cerrada"};
   return (unsigned)e < sizeof(t) / sizeof(t[0]) ? t[e] : "?";
}

static void cambiar_estado(Pc *pc, PcEstado e)
{
   if (pc->estado == e) {
      return;
   }
   uint64_t ahora = plat_ms();
   plat_log("rtc: %s -> %s (%u ms desde el inicio)", pc_estado_texto(pc->estado), pc_estado_texto(e),
            (unsigned)(ahora - pc->tInicio));
   pc->estado = e;
   pc->tEstado = ahora;
}

static void fallar(Pc *pc, const char *motivo)
{
   if (pc->estado != PC_FALLO) {
      snprintf(pc->motivo, sizeof(pc->motivo), "%s", motivo);
      plat_log("rtc: FALLO: %s", motivo);
      cambiar_estado(pc, PC_FALLO);
   }
}

static void ip_texto(uint32_t ip, char *t)
{
   sprintf(t, "%u.%u.%u.%u", (unsigned)(ip >> 24), (unsigned)(ip >> 16) & 255, (unsigned)(ip >> 8) & 255,
           (unsigned)ip & 255);
}

static int ipv4_leer(const char *s, uint32_t *ip)
{
   unsigned a, b, c, d;
   char resto;
   if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &resto) != 4 || a > 255 || b > 255 || c > 255 || d > 255) {
      return -1;
   }
   *ip = (a << 24) | (b << 16) | (c << 8) | d;
   return 0;
}

static int ipv6_leer(const char *s, uint8_t out[16])
{
   uint16_t g[8];
   int n = 0, doble = -1;
   const char *p = s;
   if (p[0] == ':' && p[1] == ':') {
      doble = 0;
      p += 2;
   }
   while (*p && *p != '%' && n < 8) {
      char *fin;
      unsigned long v = strtoul(p, &fin, 16);
      if (fin == p || v > 0xFFFF) {
         return -1;
      }
      g[n++] = (uint16_t)v;
      p = fin;
      if (*p == ':') {
         p++;
         if (*p == ':') {
            if (doble >= 0) {
               return -1;
            }
            doble = n;
            p++;
         }
      } else if (*p && *p != '%') {
         return -1;
      }
   }
   uint16_t todo[8] = {0};
   if (doble < 0) {
      if (n != 8) {
         return -1;
      }
      memcpy(todo, g, sizeof(todo));
   } else {
      int tras = n - doble;
      for (int i = 0; i < doble; i++) {
         todo[i] = g[i];
      }
      for (int i = 0; i < tras; i++) {
         todo[8 - tras + i] = g[doble + i];
      }
   }
   for (int i = 0; i < 8; i++) {
      wr16(out + 2 * i, todo[i]);
   }
   return 0;
}

static void texto_azar(char *t, int n)
{
   static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
   uint8_t r[64];
   rtc_azar(r, (size_t)n);
   for (int i = 0; i < n; i++) {
      t[i] = abc[r[i] % (sizeof(abc) - 1)];
   }
   t[n] = 0;
}

static int indice_remoto(const Pc *pc, const PlatDir *d)
{
   for (int i = 0; i < pc->nRem; i++) {
      if (pc->rem[i].dir.ip == d->ip && pc->rem[i].dir.puerto == d->puerto) {
         return i;
      }
   }
   return -1;
}

static int agregar_remoto(Pc *pc, uint32_t ip, uint16_t puerto, uint32_t prioridad)
{
   PlatDir d = {ip, puerto};
   int i = indice_remoto(pc, &d);
   if (i >= 0) {
      return i;
   }
   if (pc->nRem >= MAX_REMOTOS || ip == 0 || puerto == 0) {
      return -1;
   }
   Remoto *r = &pc->rem[pc->nRem];
   memset(r, 0, sizeof(*r));
   r->dir = d;
   r->prioridad = prioridad;
   return pc->nRem++;
}

// ---- creacion y oferta ----

static void en_cuadro(void *ud, const uint8_t *au, int n, int clave, uint32_t ts)
{
   (void)ts;
   Pc *pc = ud;
   if (pc->ev.video) {
      pc->ev.video(pc->ev.ud, au, n, clave);
   }
}

// Durante el corte de prueba (pc_simular_corte) no se manda ni se recibe nada, como sin Wi-Fi.
static int cortado(Pc *pc)
{
   if (!pc->cortadoHasta) {
      return 0;
   }
   if (plat_ms() < pc->cortadoHasta) {
      return 1;
   }
   pc->cortadoHasta = 0;
   plat_log("rtc: PRUEBA: termino el corte simulado");
   return 0;
}

static int udp_enviar(Pc *pc, const PlatDir *a, const void *d, int n)
{
   return cortado(pc) ? n : plat_udp_enviar(pc->sock, a, d, n);
}

static void rtcp_mandar(Pc *pc, uint8_t *b, int n)
{
   if (!pc->srtpListo || pc->elegido < 0) {
      return;
   }
   int m = srtp_cerrar_rtcp(&pc->salida, b, n);
   udp_enviar(pc, &pc->rem[pc->elegido].dir, b, m);
}

static void en_nack(void *ud, uint16_t pid, uint16_t blp)
{
   Pc *pc = ud;
   if (!pc->ssrcVideo) {
      return;
   }
   uint8_t *b = pc->rtcp;
   b[0] = 0x81; // FMT 1: NACK generico
   b[1] = 205;
   wr16(b + 2, 3);
   wr32(b + 4, pc->miSsrc);
   wr32(b + 8, pc->ssrcVideo);
   wr16(b + 12, pid);
   wr16(b + 14, blp);
   rtcp_mandar(pc, b, 16);
   pc->estad.nacks++;
}

Pc *pc_crear(const PcEventos *ev, const PcCanal *canales, int nCanales)
{
   if (rtc_iniciar() < 0) {
      return NULL;
   }
   Pc *pc = calloc(1, sizeof(*pc));
   if (!pc) {
      return NULL;
   }
   pc->ev = *ev;
   for (int i = 0; i < nCanales && i < MAX_CANALES; i++) {
      snprintf(pc->canales[i].etiqueta, sizeof(pc->canales[i].etiqueta), "%s", canales[i].etiqueta);
      snprintf(pc->canales[i].protocolo, sizeof(pc->canales[i].protocolo), "%s", canales[i].protocolo);
      pc->canales[i].sid = canales[i].sid;
      pc->canales[i].tipo = canales[i].tipo;
      pc->canales[i].param = canales[i].param;
      pc->nCanales++;
   }
   pc->sock = -1;
   pc->elegido = -1;
   pc->ptVideo = PT_VIDEO;
   pc->ptAudio = PT_AUDIO;
   pc->ptRtx = -1;
   pc->tasaBps = 10000000;
   pc->tInicio = plat_ms();
   rtc_azar(&pc->desempate, sizeof(pc->desempate));
   rtc_azar(&pc->miSsrc, sizeof(pc->miSsrc));
   rtc_azar(&pc->azar, sizeof(pc->azar));
   texto_azar(pc->ufrag, 8);
   texto_azar(pc->pwd, 24);
   JitterEventos je = {en_cuadro, en_nack, pc};
   pc->jitter = jitter_crear(&je);
   if (!pc->jitter) {
      free(pc);
      return NULL;
   }
   return pc;
}

static void buscar_srflx(Pc *pc)
{
   uint32_t ip;
   if (plat_resolver("stun.l.google.com", &ip) < 0) {
      plat_log("rtc: no se pudo resolver el servidor STUN (sin candidato publico)");
      return;
   }
   PlatDir d = {ip, 19302};
   for (;;) {
      uint8_t tid[12];
      rtc_azar(tid, sizeof(tid));
      StunArmado s;
      stun_empezar(&s, STUN_PETICION, tid);
      stun_terminar(&s, NULL, 1);
      uint32_t otros = 0;
      for (int intento = 0; intento < 3 && !pc->tieneSrflx; intento++) {
         udp_enviar(pc, &d, s.b, s.n);
         uint64_t fin = plat_ms() + 400;
         while (plat_ms() < fin && !pc->tieneSrflx) {
            PlatDir de;
            int n = plat_udp_recibir(pc->sock, &de, pc->buf, sizeof(pc->buf), 50);
            StunMsg m;
            if (n > 0 && stun_leer(pc->buf, n, &m) == 0 && m.tipo == STUN_EXITO && !memcmp(m.tid, tid, 12) &&
                m.tieneMapeada) {
               pc->tieneSrflx = 1;
               pc->ipPublica = m.ipMapeada;
               pc->puertoPublico = m.puertoMapeado;
            } else if (n > 0) {
               otros++;
            }
         }
      }
      if (pc->tieneSrflx) {
         break;
      }
      // Sin respuesta: los contadores al registro y, si la plataforma tiene otra configuracion del socket, otra vez.
      if (otros) {
         plat_log("rtc: llegaron %u datagramas que no eran la respuesta del STUN", otros);
      }
      plat_udp_diag("STUN sin respuesta");
      int otro = plat_udp_otro_modo(pc->sock);
      if (otro < 0) {
         break;
      }
      pc->sock = otro;
      pc->puertoLocal = (uint16_t)plat_udp_puerto(otro);
      plat_log("rtc: STUN otra vez con otra configuracion del socket (puerto %u)", pc->puertoLocal);
   }
   if (pc->tieneSrflx) {
      char t[16];
      ip_texto(pc->ipPublica, t);
      plat_log("rtc: direccion publica %s:%u", t, pc->puertoPublico);
   } else {
      plat_log("rtc: el servidor STUN no contesto (sin candidato publico)");
   }
}

static int linea_candidato(const Pc *pc, int i, char *out, int max)
{
   char a[16], b[16];
   if (i == 0) {
      ip_texto(pc->ipLocal, a);
      return snprintf(out, (size_t)max, "candidate:1 1 udp 2130706431 %s %u typ host", a, pc->puertoLocal);
   }
   if (i == 1 && pc->tieneSrflx && (pc->ipPublica != pc->ipLocal || pc->puertoPublico != pc->puertoLocal)) {
      ip_texto(pc->ipPublica, a);
      ip_texto(pc->ipLocal, b);
      return snprintf(out, (size_t)max, "candidate:2 1 udp 1694498815 %s %u typ srflx raddr %s rport %u", a,
                      pc->puertoPublico, b, pc->puertoLocal);
   }
   return -1;
}

int pc_candidatos(Pc *pc, char (*lineas)[160], int max)
{
   int n = 0;
   for (int i = 0; i < 2 && n < max; i++) {
      if (linea_candidato(pc, i, lineas[n], 160) > 0) {
         n++;
      }
   }
   return n;
}

const char *pc_ufrag(const Pc *pc)
{
   return pc->ufrag;
}

const char *pc_pwd(const Pc *pc)
{
   return pc->pwd;
}

typedef struct
{
   char *p;
   int n, max;
} Texto;

static void tx(Texto *t, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void tx(Texto *t, const char *fmt, ...)
{
   if (t->n >= t->max - 1) {
      return;
   }
   va_list ap;
   va_start(ap, fmt);
   int k = vsnprintf(t->p + t->n, (size_t)(t->max - t->n), fmt, ap);
   va_end(ap);
   if (k > 0) {
      t->n += k;
      if (t->n > t->max - 1) {
         t->n = t->max - 1;
      }
   }
}

static void tx_comun(Pc *pc, Texto *t, int mid)
{
   tx(t, "c=IN IP4 0.0.0.0\r\n");
   if (mid < 2) {
      tx(t, "a=rtcp:9 IN IP4 0.0.0.0\r\n");
   }
   tx(t, "a=ice-ufrag:%s\r\na=ice-pwd:%s\r\na=ice-options:trickle\r\n", pc->ufrag, pc->pwd);
   tx(t, "a=fingerprint:sha-256 %s\r\na=setup:active\r\na=mid:%d\r\n", rtc_huella(), mid);
}

static void tx_candidatos(Pc *pc, Texto *t)
{
   char l[160];
   for (int i = 0; i < 2; i++) {
      if (linea_candidato(pc, i, l, sizeof(l)) > 0) {
         tx(t, "a=%s\r\n", l);
      }
   }
   tx(t, "a=end-of-candidates\r\n");
}

// El socket UDP y los candidatos propios (la IP local y la publica que da el STUN de Google).
static int abrir_socket(Pc *pc)
{
   if (pc->sock >= 0) {
      return 0;
   }
   pc->sock = plat_udp_abrir();
   if (pc->sock < 0) {
      plat_log("rtc: no se pudo abrir el socket UDP");
      return -1;
   }
   pc->puertoLocal = (uint16_t)plat_udp_puerto(pc->sock);
   if (plat_ip_local(&pc->ipLocal) < 0) {
      plat_log("rtc: no se supo la IP local");
      return -1;
   }
   char t[16];
   ip_texto(pc->ipLocal, t);
   plat_log("rtc: socket UDP en %s:%u", t, pc->puertoLocal);
   buscar_srflx(pc);
   return 0;
}

int pc_oferta(Pc *pc, char *sdp, int max)
{
   if (abrir_socket(pc) < 0) {
      return -1;
   }
   uint64_t sesion;
   rtc_azar(&sesion, sizeof(sesion));
   Texto t = {sdp, 0, max};
   sdp[0] = 0;
   tx(&t, "v=0\r\no=- %llu 2 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\n",
      (unsigned long long)(sesion & 0x7FFFFFFFFFFFFFFFull));
   tx(&t, "a=group:BUNDLE 0 1 2\r\na=msid-semantic: WMS\r\n");
   // audio: Opus estereo, solo recibir (como el cliente nativo que green-nx copio)
   tx(&t, "m=audio 9 UDP/TLS/RTP/SAVPF %d\r\n", PT_AUDIO);
   tx_comun(pc, &t, 0);
   tx(&t, "a=recvonly\r\na=rtcp-mux\r\na=rtcp-rsize\r\n");
   tx(&t, "a=rtpmap:%d opus/48000/2\r\na=fmtp:%d minptime=10;useinbandfec=1;stereo=1\r\n", PT_AUDIO, PT_AUDIO);
   tx_candidatos(pc, &t);
   // video: la plantilla H.264 que xCloud acepta (green-nx): sin packetization-mode cae a un modo de baja tasa
   tx(&t, "m=video 9 UDP/TLS/RTP/SAVPF %d\r\n", PT_VIDEO);
   tx_comun(pc, &t, 1);
   tx(&t, "a=recvonly\r\na=rtcp-mux\r\na=rtcp-rsize\r\n");
   tx(&t, "a=rtpmap:%d H264/90000\r\n", PT_VIDEO);
   tx(&t, "a=rtcp-fb:%d goog-remb\r\na=rtcp-fb:%d ccm fir\r\na=rtcp-fb:%d nack\r\na=rtcp-fb:%d nack pli\r\n",
      PT_VIDEO, PT_VIDEO, PT_VIDEO, PT_VIDEO);
   tx(&t,
      "a=fmtp:%d level-asymmetry-allowed=0;packetization-mode=1;profile-level-id=42e01f;max-fs=3600;"
      "max-mbps=108000\r\n",
      PT_VIDEO);
   tx_candidatos(pc, &t);
   // canales de datos
   tx(&t, "m=application 9 UDP/DTLS/SCTP webrtc-datachannel\r\n");
   tx_comun(pc, &t, 2);
   tx(&t, "a=sctp-port:%d\r\na=max-message-size:262144\r\n", PUERTO_SCTP);
   tx_candidatos(pc, &t);
   if (t.n >= max - 1) {
      plat_log("rtc: la oferta no cupo en %d bytes", max);
      return -1;
   }
   return t.n;
}

// ---- respuesta y candidatos remotos ----

static int empieza(const char *s, const char *p)
{
   return strncmp(s, p, strlen(p)) == 0;
}

int pc_candidato(Pc *pc, const char *linea)
{
   if (empieza(linea, "a=")) {
      linea += 2;
   }
   if (!empieza(linea, "candidate:")) {
      return -1;
   }
   char f[8][64];
   int k = sscanf(linea + 10, "%63s %63s %63s %63s %63s %63s %63s %63s", f[0], f[1], f[2], f[3], f[4], f[5], f[6],
                  f[7]);
   if (k < 6 || atoi(f[1]) != 1 || (strcmp(f[2], "udp") != 0 && strcmp(f[2], "UDP") != 0)) {
      return -1;
   }
   uint32_t prioridad = (uint32_t)strtoul(f[3], NULL, 10);
   int puerto = atoi(f[5]);
   char t[16];
   if (strchr(f[4], ':')) {
      uint8_t v6[16];
      if (ipv6_leer(f[4], v6) < 0) {
         return -1;
      }
      if (!(v6[0] == 0x20 && v6[1] == 0x01 && v6[2] == 0 && v6[3] == 0)) {
         return -1; // IPv6 de verdad: esta conexion es solo IPv4
      }
      // Teredo: la IPv4 y el puerto del cliente van invertidos bit a bit al final de la direccion
      uint32_t ip = ~rd32(v6 + 12);
      uint16_t pt = (uint16_t)~rd16(v6 + 10);
      int a = agregar_remoto(pc, ip, pt, prioridad);
      int b = agregar_remoto(pc, ip, 9002, prioridad); // xCloud tambien escucha en 9002
      ip_texto(ip, t);
      plat_log("rtc: candidato remoto Teredo -> %s:%u y %s:9002", t, pt, t);
      return a >= 0 || b >= 0 ? 0 : -1;
   }
   uint32_t ip;
   if (ipv4_leer(f[4], &ip) < 0 || puerto <= 0 || puerto > 65535) {
      return -1;
   }
   if (agregar_remoto(pc, ip, (uint16_t)puerto, prioridad) < 0) {
      return -1;
   }
   ip_texto(ip, t);
   plat_log("rtc: candidato remoto %s:%d (prioridad %u, %s)", t, puerto, (unsigned)prioridad, k >= 8 ? f[7] : "?");
   return 0;
}

int pc_num_remotos(const Pc *pc)
{
   return pc->nRem;
}

int pc_respuesta(Pc *pc, const char *sdp)
{
   int seccion = 0; // 1 audio, 2 video, 3 datos
   const char *p = sdp;
   char l[1024];
   while (*p) {
      const char *fin = strchr(p, '\n');
      int n = fin ? (int)(fin - p) : (int)strlen(p);
      int m = n < (int)sizeof(l) - 1 ? n : (int)sizeof(l) - 1;
      memcpy(l, p, (size_t)m);
      l[m] = 0;
      while (m > 0 && (l[m - 1] == '\r' || l[m - 1] == ' ')) {
         l[--m] = 0;
      }
      p += n + (fin ? 1 : 0);
      if (empieza(l, "m=")) {
         seccion = empieza(l, "m=audio") ? 1 : empieza(l, "m=video") ? 2 : 3;
         if (seccion == 2 && atoi(l + 8) == 0) {
            pc->videoRechazado = 1;
         }
      } else if (empieza(l, "a=ice-ufrag:")) {
         if (!pc->ufragRemoto[0]) {
            snprintf(pc->ufragRemoto, sizeof(pc->ufragRemoto), "%.127s", l + 12);
         }
      } else if (empieza(l, "a=ice-pwd:")) {
         if (!pc->pwdRemoto[0]) {
            snprintf(pc->pwdRemoto, sizeof(pc->pwdRemoto), "%.255s", l + 10);
         }
      } else if (empieza(l, "a=ice-lite")) {
         pc->iceLite = 1;
      } else if (empieza(l, "a=fingerprint:sha-256 ") || empieza(l, "a=fingerprint:SHA-256 ")) {
         if (!pc->huellaRemota[0]) {
            snprintf(pc->huellaRemota, sizeof(pc->huellaRemota), "%.127s", l + 22);
         }
      } else if (empieza(l, "a=setup:")) {
         if (strcmp(l + 8, "active") == 0) {
            plat_log("rtc: el servidor quiere ser el cliente DTLS (a=setup:active); no esta soportado");
            return -1;
         }
      } else if (empieza(l, "a=rtpmap:")) {
         int pt = atoi(l + 9);
         if (seccion == 2 && strstr(l, "H264/90000") && !pc->ptVideoRespuesta) {
            pc->ptVideo = pt;
            pc->ptVideoRespuesta = 1;
         } else if (seccion == 1 && (strstr(l, "opus/") || strstr(l, "OPUS/"))) {
            pc->ptAudio = pt;
         }
      } else if (empieza(l, "a=ssrc:")) {
         uint32_t ssrc = (uint32_t)strtoul(l + 7, NULL, 10);
         if (seccion == 2 && !pc->ssrcVideo) {
            pc->ssrcVideo = ssrc;
         } else if (seccion == 1 && !pc->ssrcAudio) {
            pc->ssrcAudio = ssrc;
         }
      } else if (empieza(l, "a=candidate:")) {
         pc_candidato(pc, l + 2);
      }
   }
   if (!pc->ufragRemoto[0] || !pc->pwdRemoto[0] || !pc->huellaRemota[0]) {
      plat_log("rtc: a la respuesta le falta ice-ufrag, ice-pwd o fingerprint");
      return -1;
   }
   plat_log("rtc: respuesta: ICE %s, video PT %d%s, audio PT %d, SSRC video %u", pc->iceLite ? "lite" : "completo",
            pc->ptVideo, pc->videoRechazado ? " (RECHAZADO)" : "", pc->ptAudio, (unsigned)pc->ssrcVideo);
   return 0;
}

// ---- respuesta a la oferta del servidor (GeForce NOW) ----

#define MAX_SECCIONES 8
#define MAX_FORMATOS 24

typedef struct
{
   int pt;
   char codec[24]; // "H264", "rtx", "opus"... (lo de antes de la primera '/')
   char fmtp[220];
} Formato;

typedef struct
{
   char tipo[16]; // audio, video, application
   char proto[40];
   char fmts[96]; // los formatos de la linea m= (para rechazar la seccion con el primero)
   char mid[32];
   char dir[12];  // sendonly, recvonly, sendrecv, inactive ("" = sendrecv)
   int extTwcc;   // id de transport-cc en esta seccion (0 = no viene)
   Formato f[MAX_FORMATOS];
   int nf;
} Seccion;

static Formato *formato(Seccion *s, int pt)
{
   for (int i = 0; i < s->nf; i++) {
      if (s->f[i].pt == pt) {
         return &s->f[i];
      }
   }
   if (s->nf >= MAX_FORMATOS) {
      return NULL;
   }
   Formato *f = &s->f[s->nf++];
   memset(f, 0, sizeof(*f));
   f->pt = pt;
   return f;
}

static const Formato *buscar_codec(const Seccion *s, const char *codec, const char *debeTener)
{
   for (int i = 0; i < s->nf; i++) {
      if (strcasecmp(s->f[i].codec, codec) == 0 && (!debeTener || strstr(s->f[i].fmtp, debeTener))) {
         return &s->f[i];
      }
   }
   return NULL;
}

// El RTX de 'pt': el formato "rtx" con apt=pt en su fmtp.
static const Formato *buscar_rtx(const Seccion *s, int pt)
{
   for (int i = 0; i < s->nf; i++) {
      const char *a = strstr(s->f[i].fmtp, "apt=");
      if (strcasecmp(s->f[i].codec, "rtx") == 0 && a && atoi(a + 4) == pt) {
         return &s->f[i];
      }
   }
   return NULL;
}

static int leer_secciones(const char *sdp, Seccion *sec, int max)
{
   int n = 0;
   Seccion *s = NULL;
   const char *p = sdp;
   char l[512];
   while (*p) {
      const char *fin = strchr(p, '\n');
      int largo = fin ? (int)(fin - p) : (int)strlen(p);
      int m = largo < (int)sizeof(l) - 1 ? largo : (int)sizeof(l) - 1;
      memcpy(l, p, (size_t)m);
      l[m] = 0;
      while (m > 0 && (l[m - 1] == '\r' || l[m - 1] == ' ')) {
         l[--m] = 0;
      }
      p += largo + (fin ? 1 : 0);
      if (empieza(l, "m=")) {
         if (n >= max) {
            s = NULL;
            continue;
         }
         s = &sec[n++];
         memset(s, 0, sizeof(*s));
         int puerto = 0, k = 0;
         sscanf(l + 2, "%15s %d %39s %n", s->tipo, &puerto, s->proto, &k);
         snprintf(s->fmts, sizeof(s->fmts), "%s", k > 0 ? l + 2 + k : "0");
         snprintf(s->mid, sizeof(s->mid), "%d", n - 1);
      } else if (!s) {
         continue;
      } else if (empieza(l, "a=mid:")) {
         snprintf(s->mid, sizeof(s->mid), "%.31s", l + 6);
      } else if (strcmp(l, "a=sendonly") == 0 || strcmp(l, "a=recvonly") == 0 || strcmp(l, "a=sendrecv") == 0 ||
                 strcmp(l, "a=inactive") == 0) {
         snprintf(s->dir, sizeof(s->dir), "%.11s", l + 2);
      } else if (empieza(l, "a=extmap:")) {
         const char *uri = strchr(l, ' ');
         if (uri && strcmp(uri + 1, URI_TWCC) == 0) {
            s->extTwcc = atoi(l + 9);
         }
      } else if (empieza(l, "a=rtpmap:")) {
         Formato *f = formato(s, atoi(l + 9));
         const char *c = strchr(l, ' ');
         if (f && c) {
            snprintf(f->codec, sizeof(f->codec), "%.*s", (int)strcspn(c + 1, "/"), c + 1);
         }
      } else if (empieza(l, "a=fmtp:")) {
         Formato *f = formato(s, atoi(l + 7));
         const char *c = strchr(l, ' ');
         if (f && c) {
            snprintf(f->fmtp, sizeof(f->fmtp), "%.219s", c + 1);
         }
      }
   }
   return n;
}

static void tx_comun_mid(Pc *pc, Texto *t, const char *mid, int rtp)
{
   tx(t, "c=IN IP4 0.0.0.0\r\n");
   if (rtp) {
      tx(t, "a=rtcp:9 IN IP4 0.0.0.0\r\n");
   }
   tx(t, "a=ice-ufrag:%s\r\na=ice-pwd:%s\r\na=ice-options:trickle\r\n", pc->ufrag, pc->pwd);
   tx(t, "a=fingerprint:sha-256 %s\r\na=setup:active\r\na=mid:%s\r\n", rtc_huella(), mid);
}

int pc_responder(Pc *pc, const char *oferta, const PcOpciones *op, char *sdp, int max)
{
   if (abrir_socket(pc) < 0) {
      return -1;
   }
   if (pc_respuesta(pc, oferta) < 0) { // ICE, huella, SSRC y candidatos de la oferta
      return -1;
   }
   Seccion *sec = malloc(sizeof(Seccion) * MAX_SECCIONES);
   if (!sec) {
      return -1;
   }
   int ns = leer_secciones(oferta, sec, MAX_SECCIONES);
   // que se acepta: el primer audio que manda el servidor, el primer video con H.264 (packetization-mode=1), los
   // canales de datos; el audio que el servidor recibe (microfono) queda inactivo
   int acepta[MAX_SECCIONES] = {0}; // 0 rechazada, 1 recibir, 2 inactiva
   const Formato *h264 = NULL, *rtx = NULL, *opus = NULL;
   int hayAudio = 0, hayVideo = 0, hayDatos = 0, extTwcc = 0;
   for (int i = 0; i < ns; i++) {
      Seccion *s = &sec[i];
      int servidorManda = strcmp(s->dir, "recvonly") != 0 && strcmp(s->dir, "inactive") != 0;
      if (strcmp(s->tipo, "video") == 0 && !hayVideo && servidorManda) {
         h264 = buscar_codec(s, "H264", "packetization-mode=1");
         if (h264) {
            rtx = buscar_rtx(s, h264->pt);
            acepta[i] = 1;
            hayVideo = 1;
            extTwcc = s->extTwcc;
         }
      } else if (strcmp(s->tipo, "audio") == 0 && servidorManda && !hayAudio) {
         opus = buscar_codec(s, "opus", NULL);
         if (opus) {
            acepta[i] = 1;
            hayAudio = 1;
         }
      } else if (strcmp(s->tipo, "audio") == 0 && buscar_codec(s, "opus", NULL)) {
         acepta[i] = 2;
      } else if (strcmp(s->tipo, "application") == 0 && !hayDatos && strstr(s->proto, "SCTP")) {
         acepta[i] = 1;
         hayDatos = 1;
      }
   }
   if (!hayVideo) {
      plat_log("rtc: la oferta no trae video H.264 con packetization-mode=1");
      free(sec);
      return -1;
   }
   pc->ptVideo = h264->pt;
   pc->ptRtx = rtx ? rtx->pt : -1;
   if (opus) {
      pc->ptAudio = opus->pt;
   }
   pc->extTwcc = op->twcc ? extTwcc : 0;
   if (pc->extTwcc && !pc->tw) {
      pc->tw = calloc(1, sizeof(Twcc));
      if (!pc->tw) {
         pc->extTwcc = 0;
      } else {
         pc->tw->maxSeq = -1;
      }
   }
   pc->tasaBps = (uint32_t)op->kbps * 1000u;
   // el servidor de prueba (aiortc) es un agente ICE completo que tambien quiere controlar: asi siempre gana el
   // nuestro (con GeForce NOW, ICE lite, no importa)
   pc->desempate = 0xFFFFFFFFFFFFFFFFull;

   uint64_t sesion;
   rtc_azar(&sesion, sizeof(sesion));
   Texto t = {sdp, 0, max};
   sdp[0] = 0;
   tx(&t, "v=0\r\no=- %llu 2 IN IP4 127.0.0.1\r\ns=-\r\nt=0 0\r\na=group:BUNDLE",
      (unsigned long long)(sesion & 0x7FFFFFFFFFFFFFFFull));
   for (int i = 0; i < ns; i++) {
      if (acepta[i]) {
         tx(&t, " %s", sec[i].mid);
      }
   }
   tx(&t, "\r\na=msid-semantic: WMS *\r\n");
   for (int i = 0; i < ns; i++) {
      const Seccion *s = &sec[i];
      if (!acepta[i]) {
         char primero[16] = "0";
         sscanf(s->fmts, "%15s", primero);
         tx(&t, "m=%s 0 %s %s\r\nc=IN IP4 0.0.0.0\r\na=mid:%s\r\n", s->tipo, s->proto, primero, s->mid);
         continue;
      }
      int esVideo = strcmp(s->tipo, "video") == 0, esDatos = strcmp(s->tipo, "application") == 0;
      int twcc = pc->extTwcc && s->extTwcc == pc->extTwcc;
      if (esDatos) {
         tx(&t, "m=application 9 %s webrtc-datachannel\r\n", s->proto);
         tx_comun_mid(pc, &t, s->mid, 0);
         tx(&t, "a=sctp-port:%d\r\na=max-message-size:262144\r\n", PUERTO_SCTP);
      } else if (esVideo) {
         if (rtx) {
            tx(&t, "m=video 9 %s %d %d\r\n", s->proto, h264->pt, rtx->pt);
         } else {
            tx(&t, "m=video 9 %s %d\r\n", s->proto, h264->pt);
         }
         // b=AS justo despues de m= como lo mando el cliente de prueba de la fase 0 (NVIDIA lo acepto)
         tx(&t, "b=AS:%d\r\n", op->kbps);
         tx_comun_mid(pc, &t, s->mid, 1);
         tx(&t, "a=recvonly\r\na=rtcp-mux\r\na=rtcp-rsize\r\n");
         if (twcc) {
            tx(&t, "a=extmap:%d %s\r\n", s->extTwcc, URI_TWCC);
         }
         tx(&t, "a=rtpmap:%d H264/90000\r\n", h264->pt);
         if (twcc) {
            tx(&t, "a=rtcp-fb:%d transport-cc\r\n", h264->pt);
         }
         tx(&t, "a=rtcp-fb:%d ccm fir\r\na=rtcp-fb:%d nack\r\na=rtcp-fb:%d nack pli\r\n", h264->pt, h264->pt, h264->pt);
         tx(&t, "a=fmtp:%d %s\r\n", h264->pt, h264->fmtp);
         if (rtx) {
            tx(&t, "a=rtpmap:%d rtx/90000\r\na=fmtp:%d %s\r\n", rtx->pt, rtx->pt, rtx->fmtp);
         }
      } else {
         const Formato *o = acepta[i] == 1 ? opus : buscar_codec(s, "opus", NULL);
         tx(&t, "m=audio 9 %s %d\r\n", s->proto, o->pt);
         tx_comun_mid(pc, &t, s->mid, 1);
         tx(&t, "a=%s\r\na=rtcp-mux\r\na=rtcp-rsize\r\n", acepta[i] == 1 ? "recvonly" : "inactive");
         if (twcc) {
            tx(&t, "a=extmap:%d %s\r\n", s->extTwcc, URI_TWCC);
         }
         tx(&t, "a=rtpmap:%d opus/48000/2\r\n", o->pt);
         if (twcc) {
            tx(&t, "a=rtcp-fb:%d transport-cc\r\n", o->pt);
         }
         tx(&t, "a=fmtp:%d minptime=10;useinbandfec=1;stereo=1\r\n", o->pt);
      }
      tx_candidatos(pc, &t);
   }
   free(sec);
   if (t.n >= max - 1) {
      plat_log("rtc: la respuesta no cupo en %d bytes", max);
      return -1;
   }
   plat_log("rtc: respuesta armada: video H.264 PT %d%s, audio PT %d, transport-cc %s (extension %d), REMB %u kbps",
            pc->ptVideo, pc->ptRtx >= 0 ? " con RTX" : " sin RTX", pc->ptAudio, pc->extTwcc ? "si" : "no",
            pc->extTwcc, (unsigned)(pc->tasaBps / 1000));
   return t.n;
}

// ---- ICE ----

static void mandar_comprobacion(Pc *pc, int i, int tipo)
{
   Trans *t = &pc->trans[pc->sigTrans];
   pc->sigTrans = (pc->sigTrans + 1) % MAX_TRANS;
   rtc_azar(t->tid, sizeof(t->tid));
   t->remoto = i;
   t->tipo = tipo;
   t->usado = 1;
   t->cuando = plat_ms();
   StunArmado s;
   stun_empezar(&s, STUN_PETICION, t->tid);
   char usuario[300];
   int lu = snprintf(usuario, sizeof(usuario), "%s:%s", pc->ufragRemoto, pc->ufrag);
   stun_attr(&s, STUN_A_USERNAME, usuario, lu);
   stun_attr32(&s, STUN_A_PRIORITY, PRIORIDAD_REFLEJO);
   stun_attr64(&s, STUN_A_ICE_CONTROLLING, pc->desempate);
   if (tipo == 1) {
      stun_attr(&s, STUN_A_USE_CANDIDATE, NULL, 0);
   }
   stun_terminar(&s, pc->pwdRemoto, 1);
   udp_enviar(pc, &pc->rem[i].dir, s.b, s.n);
   pc->rem[i].ultimo = t->cuando;
   pc->rem[i].intentos++;
}

static int dtls_enviar(void *ud, const uint8_t *d, int n)
{
   Pc *pc = ud;
   return udp_enviar(pc, &pc->rem[pc->elegido].dir, d, n);
}

static void sctp_salida(void *ud, const uint8_t *d, int n)
{
   Pc *pc = ud;
   dtls_escribir(pc->dtls, d, n);
}

static Canal *canal_sid(Pc *pc, uint16_t sid)
{
   for (int i = 0; i < pc->nCanales; i++) {
      if (pc->canales[i].sid == sid) {
         return &pc->canales[i];
      }
   }
   return NULL;
}

static void abrir_canales(Pc *pc)
{
   for (int i = 0; i < pc->nCanales; i++) {
      Canal *c = &pc->canales[i];
      uint8_t m[12 + 64];
      int le = (int)strlen(c->etiqueta), lp = (int)strlen(c->protocolo);
      m[0] = 0x03;   // DATA_CHANNEL_OPEN
      m[1] = c->tipo; // (lo que se manda por aqui igual va confiable: este SCTP no tiene FORWARD-TSN)
      wr16(m + 2, 0);
      wr32(m + 4, c->param);
      wr16(m + 8, (uint16_t)le);
      wr16(m + 10, (uint16_t)lp);
      memcpy(m + 12, c->etiqueta, (size_t)le);
      memcpy(m + 12 + le, c->protocolo, (size_t)lp);
      sctp_enviar(pc->sctp, c->sid, 50, m, 12 + le + lp);
   }
   plat_log("rtc: %d canales de datos abiertos", pc->nCanales);
}

static void sctp_abierta(void *ud)
{
   Pc *pc = ud;
   abrir_canales(pc);
   cambiar_estado(pc, PC_LISTA);
   if (pc->ev.canales) {
      pc->ev.canales(pc->ev.ud);
   }
}

static void sctp_mensaje(void *ud, uint16_t sid, uint32_t ppid, const uint8_t *d, int n)
{
   Pc *pc = ud;
   Canal *c = canal_sid(pc, sid);
   if (ppid == 50) { // DCEP
      if (n >= 1 && d[0] == 0x02) {
         if (c && !c->confirmado) {
            c->confirmado = 1;
            plat_log("rtc: canal '%s' confirmado", c->etiqueta);
         }
      } else if (n >= 12 && d[0] == 0x03) {
         int le = rd16(d + 8), lp = rd16(d + 10);
         if (12 + le + lp <= n && !c && pc->nCanales < MAX_CANALES) {
            c = &pc->canales[pc->nCanales++];
            snprintf(c->etiqueta, sizeof(c->etiqueta), "%.*s", le, (const char *)d + 12);
            snprintf(c->protocolo, sizeof(c->protocolo), "%.*s", lp, (const char *)d + 12 + le);
            c->sid = sid;
            c->confirmado = 1;
            plat_log("rtc: el servidor abrio el canal '%s' (%s) en el flujo %u", c->etiqueta, c->protocolo, sid);
         }
         uint8_t ack = 0x02;
         sctp_enviar(pc->sctp, sid, 50, &ack, 1);
      }
      return;
   }
   int texto = ppid == 51 || ppid == 56;
   if (ppid == 56 || ppid == 57) {
      n = 0;
   }
   if (pc->ev.mensaje) {
      pc->ev.mensaje(pc->ev.ud, c ? c->etiqueta : "?", texto, d, n);
   }
}

static void al_conectar_dtls(Pc *pc)
{
   if (pc->sctp || pc->estado == PC_FALLO) {
      return;
   }
   uint8_t ck[16], cs[14], sk[16], ss[14];
   int perfil;
   if (dtls_claves_srtp(pc->dtls, ck, cs, sk, ss, &perfil) < 0) {
      fallar(pc, "sin claves SRTP");
      return;
   }
   srtp_iniciar(&pc->entrada, sk, ss, perfil); // lo que manda el servidor
   srtp_iniciar(&pc->salida, ck, cs, perfil);
   pc->srtpListo = 1;
   SctpEventos se = {sctp_salida, sctp_mensaje, sctp_abierta, pc};
   pc->sctp = sctp_crear(&se, PUERTO_SCTP);
   if (!pc->sctp) {
      fallar(pc, "sin memoria para SCTP");
      return;
   }
   cambiar_estado(pc, PC_SCTP);
   sctp_conectar(pc->sctp);
   pc->pedirClave = 1;
   pc->tRr = 0;
}

static void dtls_datos(void *ud, const uint8_t *d, int n)
{
   Pc *pc = ud;
   al_conectar_dtls(pc);
   if (pc->sctp) {
      sctp_recibir(pc->sctp, d, n);
   }
}

static void empezar_dtls(Pc *pc)
{
   char t[16];
   ip_texto(pc->rem[pc->elegido].dir.ip, t);
   plat_log("rtc: ICE listo con %s:%u", t, pc->rem[pc->elegido].dir.puerto);
   cambiar_estado(pc, PC_DTLS);
   pc->tConsent = pc->tUltimoConsent = plat_ms();
   pc->dtls = dtls_crear(dtls_enviar, dtls_datos, pc);
   if (!pc->dtls) {
      fallar(pc, "no se pudo preparar DTLS");
      return;
   }
   if (dtls_empezar(pc->dtls, pc->huellaRemota) < 0) {
      fallar(pc, "DTLS no arranco");
   }
}

static void stun_entrante(Pc *pc, const PlatDir *de, const uint8_t *d, int n)
{
   StunMsg m;
   if (stun_leer(d, n, &m) < 0) {
      return;
   }
   if (m.tipo == STUN_PETICION) {
      int lu = (int)strlen(pc->ufrag);
      if (!m.usuario || m.largoUsuario <= lu || memcmp(m.usuario, pc->ufrag, (size_t)lu) != 0 ||
          m.usuario[lu] != ':') {
         return;
      }
      if (!stun_integridad_ok(d, n, &m, pc->pwd)) {
         if (pc->estad.stunPeticiones == 0) {
            plat_log("rtc: peticion STUN con firma mala");
         }
         return;
      }
      StunArmado r;
      stun_empezar(&r, STUN_EXITO, m.tid);
      stun_attr_xor_dir(&r, de->ip, de->puerto);
      stun_terminar(&r, pc->pwd, 1);
      udp_enviar(pc, de, r.b, r.n);
      if (pc->estad.stunPeticiones++ == 0) {
         char t[16];
         ip_texto(de->ip, t);
         plat_log("rtc: el servidor tambien comprueba (desde %s:%u)", t, de->puerto);
      }
      if (indice_remoto(pc, de) < 0) {
         agregar_remoto(pc, de->ip, de->puerto, m.prioridad);
      }
      return;
   }
   if (m.tipo != STUN_EXITO && m.tipo != STUN_ERROR) {
      return;
   }
   Trans *t = NULL;
   for (int i = 0; i < MAX_TRANS; i++) {
      if (pc->trans[i].usado && memcmp(pc->trans[i].tid, m.tid, 12) == 0) {
         t = &pc->trans[i];
         break;
      }
   }
   if (!t) {
      return;
   }
   t->usado = 0;
   if (!stun_integridad_ok(d, n, &m, pc->pwdRemoto)) {
      plat_log("rtc: respuesta STUN con firma mala");
      return;
   }
   if (m.tipo == STUN_ERROR) {
      plat_log("rtc: error STUN %d", m.codigoError);
      return;
   }
   uint64_t ahora = plat_ms();
   if (t->tipo == 0) {
      pc->rem[t->remoto].exito = 1;
      if (pc->elegido < 0 && pc->estado == PC_ICE) {
         char ip[16];
         ip_texto(pc->rem[t->remoto].dir.ip, ip);
         plat_log("rtc: %s:%u contesto en %u ms; nominando", ip, pc->rem[t->remoto].dir.puerto,
                  (unsigned)(ahora - t->cuando));
         pc->elegido = t->remoto;
         pc->intentosNom = 0;
         pc->tNom = ahora;
         mandar_comprobacion(pc, pc->elegido, 1);
      }
   } else if (t->tipo == 1) {
      if (!pc->nominado && t->remoto == pc->elegido && pc->estado == PC_ICE) {
         pc->nominado = 1;
         empezar_dtls(pc);
      }
   } else {
      if (ahora - pc->tUltimoConsent > 5000) {
         plat_log("rtc: el servidor volvio a contestar el consentimiento (tras %u s)",
                  (unsigned)((ahora - pc->tUltimoConsent) / 1000));
      }
      pc->tUltimoConsent = ahora;
      pc->avisoConsent = 0;
   }
}

static void ice_tiempo(Pc *pc, uint64_t ahora)
{
   if (pc->estado != PC_ICE) {
      return;
   }
   if (ahora - pc->tEstado > 20000) {
      plat_udp_diag("ICE sin respuesta");
      fallar(pc, "ningun candidato del servidor contesto (ICE)");
      return;
   }
   if (pc->elegido < 0) {
      if (pc->nRem == 0 || ahora - pc->tCheck < 25) {
         return;
      }
      pc->tCheck = ahora;
      for (int k = 0; k < pc->nRem; k++) {
         int i = (pc->sigRem + k) % pc->nRem;
         if (pc->rem[i].ultimo && ahora - pc->rem[i].ultimo < 250) {
            continue;
         }
         mandar_comprobacion(pc, i, 0);
         pc->sigRem = (i + 1) % pc->nRem;
         break;
      }
   } else if (!pc->nominado && ahora - pc->tNom >= 200) {
      if (++pc->intentosNom > 25) {
         fallar(pc, "el servidor no acepto la nominacion ICE");
         return;
      }
      pc->tNom = ahora;
      mandar_comprobacion(pc, pc->elegido, 1);
   }
}

void pc_arrancar(Pc *pc)
{
   plat_log("rtc: comprobando %d candidatos remotos", pc->nRem);
   cambiar_estado(pc, PC_ICE);
}

// ---- medios ----

// Largo de la cabecera RTP (con CSRC y extensiones); -1 si no cabe.
static int cabecera_rtp(const uint8_t *d, int n)
{
   int h = 12 + 4 * (d[0] & 0x0F);
   if (d[0] & 0x10) {
      if (h + 4 > n) {
         return -1;
      }
      h += 4 + 4 * rd16(d + h + 2);
   }
   return h <= n ? h : -1;
}

// El numero de transport-cc de un paquete (extension de un byte 0xBEDE o de dos bytes 0x100X); -1 si no lo trae.
static int seq_twcc(const uint8_t *d, int n, int id)
{
   if (!(d[0] & 0x10)) {
      return -1;
   }
   int p = 12 + 4 * (d[0] & 0x0F);
   if (p + 4 > n) {
      return -1;
   }
   uint16_t perfil = rd16(d + p);
   int fin = p + 4 + 4 * rd16(d + p + 2);
   if (fin > n) {
      return -1;
   }
   p += 4;
   while (p < fin) {
      int eid, largo;
      if (perfil == 0xBEDE) {
         if (d[p] == 0) { // relleno
            p++;
            continue;
         }
         eid = d[p] >> 4;
         largo = (d[p] & 0x0F) + 1;
         p++;
         if (eid == 15) {
            break;
         }
      } else if ((perfil & 0xFFF0) == 0x1000) {
         if (d[p] == 0) {
            p++;
            continue;
         }
         if (p + 2 > fin) {
            break;
         }
         eid = d[p];
         largo = d[p + 1];
         p += 2;
      } else {
         return -1;
      }
      if (p + largo > fin) {
         break;
      }
      if (eid == id && largo >= 2) {
         return rd16(d + p);
      }
      p += largo;
   }
   return -1;
}

static void twcc_anotar(Pc *pc, uint16_t seq, uint64_t us)
{
   Twcc *w = pc->tw;
   int64_t s;
   if (w->maxSeq < 0) {
      s = seq;
      w->base = w->maxSeq = s;
   } else {
      s = w->maxSeq + (int16_t)(uint16_t)(seq - (uint16_t)w->maxSeq);
      if (s < w->base) {
         return; // ya se reporto como perdido (llego muy desordenado)
      }
      if (s > w->maxSeq) {
         if (s - w->base >= TWCC_VENTANA) {
            // un salto enorme (o mucho sin poder reportar): se olvida lo pendiente
            memset(w->llegada, 0, sizeof(w->llegada));
            w->base = s;
         }
         w->maxSeq = s;
      }
   }
   w->llegada[s % TWCC_VENTANA] = (int64_t)us;
}

// Retroalimentacion transport-cc (RTPFB 15, draft-holmer-rmcat-transport-wide-cc-extensions-01): desde w->base, si
// llego cada paquete y cuanto despues del anterior (en 250 us). 0 si no habia nada que contar.
static int twcc_mandar(Pc *pc)
{
   Twcc *w = pc->tw;
   if (w->maxSeq < 0 || w->maxSeq < w->base) {
      return 0;
   }
   int n = (int)(w->maxSeq - w->base + 1);
   if (n > TWCC_MAX) {
      n = TWCC_MAX;
   }
   uint8_t sim[TWCC_MAX];
   uint8_t deltas[2 * TWCC_MAX];
   int nd = 0;
   int64_t ref = -1, previo = 0;
   for (int i = 0; i < n; i++) {
      int64_t t = w->llegada[(w->base + i) % TWCC_VENTANA];
      if (!t) {
         sim[i] = 0;
         continue;
      }
      int64_t ticks = t / 250;
      if (ref < 0) {
         ref = ticks / 256; // la hora de referencia va en pasos de 64 ms
         previo = ref * 256;
      }
      int64_t dl = ticks - previo;
      if (dl >= 0 && dl <= 255) {
         sim[i] = 1;
         deltas[nd++] = (uint8_t)dl;
      } else if (dl >= -32768 && dl <= 32767) {
         sim[i] = 2;
         wr16(deltas + nd, (uint16_t)(int16_t)dl);
         nd += 2;
      } else {
         n = i; // no cabe en este: va en el siguiente, con otra hora de referencia
         break;
      }
      previo = ticks;
   }
   if (ref < 0) {
      ref = 0; // ninguno llego en este tramo
   }
   uint8_t *b = w->buf;
   b[1] = 205;
   wr32(b + 4, pc->miSsrc);
   wr32(b + 8, pc->ssrcVideo);
   wr16(b + 12, (uint16_t)w->base);
   wr16(b + 14, (uint16_t)n);
   wr32(b + 16, ((uint32_t)(ref & 0xFFFFFF) << 8) | w->cuenta++);
   int p = 20;
   for (int i = 0; i < n;) {
      int r = 1;
      while (i + r < n && sim[i + r] == sim[i] && r < 8191) {
         r++;
      }
      if (r >= 14) { // tramo: 0 | simbolo (2 bits) | largo (13 bits)
         wr16(b + p, (uint16_t)((sim[i] << 13) | r));
         i += r;
      } else { // vector de 7 simbolos de 2 bits (los que sobran al final no cuentan)
         uint16_t c = 0xC000;
         for (int k = 0; k < 7; k++) {
            c |= (uint16_t)((i + k < n ? sim[i + k] : 0) << (12 - 2 * k));
         }
         wr16(b + p, c);
         i += 7;
      }
      p += 2;
   }
   memcpy(b + p, deltas, (size_t)nd);
   p += nd;
   int relleno = (4 - p % 4) % 4;
   for (int i = 0; i < relleno; i++) {
      b[p++] = (uint8_t)(i == relleno - 1 ? relleno : 0);
   }
   b[0] = (uint8_t)(0x80 | (relleno ? 0x20 : 0) | 15);
   wr16(b + 2, (uint16_t)(p / 4 - 1));
   rtcp_mandar(pc, b, p);
   for (int i = 0; i < n; i++) {
      w->llegada[(w->base + i) % TWCC_VENTANA] = 0;
   }
   w->base += n;
   pc->estad.twcc++;
   return 1;
}

// Un reenvio RTX (RFC 4588) vuelve a ser el paquete original: el numero de secuencia original va en los dos
// primeros bytes de la carga. Largo nuevo, 0 si era solo relleno (sondeo de ancho de banda) o -1 si no sirve.
static int rtx_desenvolver(Pc *pc, uint8_t *d, int m)
{
   int h = cabecera_rtp(d, m);
   if (h < 0) {
      return -1;
   }
   int fin = m;
   if (d[0] & 0x20) {
      int relleno = d[m - 1];
      if (relleno == 0 || relleno > m - h) {
         return -1;
      }
      fin = m - relleno;
   }
   if (fin - h < 2) {
      return 0;
   }
   uint16_t osn = rd16(d + h);
   memmove(d + h, d + h + 2, (size_t)(fin - h - 2));
   d[0] &= (uint8_t)~0x20;
   d[1] = (uint8_t)((d[1] & 0x80) | pc->ptVideo);
   wr16(d + 2, osn);
   wr32(d + 8, pc->ssrcVideo);
   return fin - 2;
}

static void rtp_entrante(Pc *pc, uint8_t *d, int n, uint64_t ahora)
{
   if (pc_prueba_perdida > 0) {
      pc->azar = pc->azar * 1103515245u + 12345u;
      if ((int)((pc->azar >> 16) % 100) < pc_prueba_perdida) {
         return;
      }
   }
   int m = srtp_abrir_rtp(&pc->entrada, d, n);
   if (m < 0) {
      if (pc->estad.srtpMalos++ < 3) {
         plat_log("rtc: paquete SRTP que no se pudo verificar (%d bytes)", n);
      }
      return;
   }
   int pt = d[1] & 0x7F;
   if (pc->extTwcc) {
      int s = seq_twcc(d, m, pc->extTwcc);
      if (s >= 0) {
         twcc_anotar(pc, (uint16_t)s, plat_us());
      }
   }
   if (pt == pc->ptRtx && pc->ptRtx >= 0) {
      pc->estad.rtx++;
      m = rtx_desenvolver(pc, d, m);
      if (m <= 0) {
         pc->estad.rtxRelleno += m == 0;
         return;
      }
      pt = pc->ptVideo;
   }
   uint32_t ssrc = rd32(d + 8);
   if (pt == pc->ptVideo) {
      if (pc->ssrcVideo != ssrc) {
         if (pc->estad.paqVideo == 0 || pc->ssrcVideo) {
            plat_log("rtc: video llega con SSRC %u", (unsigned)ssrc);
         }
         pc->ssrcVideo = ssrc;
      }
      pc->estad.paqVideo++;
      pc->estad.bytesVideo += (uint64_t)m;
      jitter_rtp(pc->jitter, d, m, ahora);
      if (jitter_quiere_clave(pc->jitter)) {
         pc->pedirClave = 2; // por video perdido
      }
   } else if (pt == pc->ptAudio) {
      pc->ssrcAudio = ssrc;
      pc->estad.paqAudio++;
      if (pc->ev.audio) {
         pc->ev.audio(pc->ev.ud, d, m);
      }
   } else {
      pc->estad.paqOtros++;
   }
}

static void rtcp_entrante(Pc *pc, uint8_t *d, int n)
{
   int m = srtp_abrir_rtcp(&pc->entrada, d, n);
   if (m < 0) {
      pc->estad.srtcpMalos++;
      return;
   }
   int p = 0;
   while (p + 4 <= m) {
      int pt = d[p + 1];
      int largo = (rd16(d + p + 2) + 1) * 4;
      if (p + largo > m) {
         break;
      }
      if (pt == 200 && largo >= 20) { // SR: para el LSR/DLSR de nuestros RR
         pc->lsr = (rd32(d + p + 8) << 16) | (rd32(d + p + 12) >> 16);
         pc->tLsr = plat_ms();
         pc->estad.sr++;
      } else if (pt == 203) {
         plat_log("rtc: el servidor mando RTCP BYE");
      }
      p += largo;
   }
}

static void procesar(Pc *pc, const PlatDir *de, uint8_t *d, int n, uint64_t ahora)
{
   uint8_t b = d[0];
   if (b < 4) {
      stun_entrante(pc, de, d, n);
      return;
   }
   if (indice_remoto(pc, de) < 0) {
      return; // DTLS y medios solo de direcciones del servidor
   }
   if (b >= 20 && b <= 63) {
      if (pc->dtls && pc->estado != PC_FALLO) {
         if (dtls_recibir(pc->dtls, d, n) < 0) {
            fallar(pc, "error de DTLS");
         } else if (dtls_conectado(pc->dtls)) {
            al_conectar_dtls(pc);
         }
      }
      return;
   }
   if (b >= 128 && b <= 191 && pc->srtpListo && n >= 12) {
      if (d[1] >= 192 && d[1] <= 223) {
         rtcp_entrante(pc, d, n);
      } else {
         rtp_entrante(pc, d, n, ahora);
      }
   }
}

static void mandar_rr(Pc *pc, uint64_t ahora)
{
   uint8_t fr = 0;
   uint32_t perd = 0, maxExt = 0;
   uint8_t *b = pc->rtcp;
   int hay = pc->ssrcVideo && jitter_reporte(pc->jitter, &fr, &perd, &maxExt);
   b[0] = (uint8_t)(0x80 | (hay ? 1 : 0));
   b[1] = 201;
   wr16(b + 2, (uint16_t)(hay ? 7 : 1));
   wr32(b + 4, pc->miSsrc);
   int p = 8;
   if (hay) {
      wr32(b + 8, pc->ssrcVideo);
      wr32(b + 12, ((uint32_t)fr << 24) | perd);
      wr32(b + 16, maxExt);
      wr32(b + 20, 0);
      wr32(b + 24, pc->lsr);
      uint32_t dlsr = pc->tLsr ? (uint32_t)(((ahora - pc->tLsr) * 65536) / 1000) : 0;
      wr32(b + 28, dlsr);
      p = 32;
   }
   // SDES con CNAME: el RR va como paquete compuesto valido (RFC 3550)
   static const char cname[] = "uforce";
   int s = p;
   b[s] = 0x81;
   b[s + 1] = 202;
   wr32(b + s + 4, pc->miSsrc);
   int q = s + 8;
   b[q++] = 1;
   b[q++] = (uint8_t)(sizeof(cname) - 1);
   memcpy(b + q, cname, sizeof(cname) - 1);
   q += (int)sizeof(cname) - 1;
   b[q++] = 0;
   while ((q - s) % 4) {
      b[q++] = 0;
   }
   wr16(b + s + 2, (uint16_t)((q - s) / 4 - 1));
   rtcp_mandar(pc, b, q);
}

static void mandar_remb(Pc *pc)
{
   if (!pc->ssrcVideo) {
      return;
   }
   uint8_t *b = pc->rtcp;
   b[0] = 0x80 | 15; // FMT 15: retroalimentacion de aplicacion
   b[1] = 206;
   wr16(b + 2, 5);
   wr32(b + 4, pc->miSsrc);
   wr32(b + 8, 0);
   memcpy(b + 12, "REMB", 4);
   b[16] = 1;
   uint32_t exp = 0, man = pc->tasaBps;
   while (man > 0x3FFFF) {
      man >>= 1;
      exp++;
   }
   b[17] = (uint8_t)((exp << 2) | ((man >> 16) & 3));
   b[18] = (uint8_t)(man >> 8);
   b[19] = (uint8_t)man;
   wr32(b + 20, pc->ssrcVideo);
   rtcp_mandar(pc, b, 24);
}

static void mandar_pli(Pc *pc)
{
   uint8_t *b = pc->rtcp;
   b[0] = 0x81; // FMT 1: PLI
   b[1] = 206;
   wr16(b + 2, 2);
   wr32(b + 4, pc->miSsrc);
   wr32(b + 8, pc->ssrcVideo);
   rtcp_mandar(pc, b, 12);
   pc->estad.plis++;
}

int pc_paso(Pc *pc, int esperaMs)
{
   if (pc->sock < 0) {
      return pc->estado;
   }
   for (int i = 0; i < 256; i++) {
      PlatDir de;
      int n = plat_udp_recibir(pc->sock, &de, pc->buf, sizeof(pc->buf), i == 0 ? esperaMs : 0);
      if (n <= 0) {
         break;
      }
      if (cortado(pc)) {
         continue;
      }
      procesar(pc, &de, pc->buf, n, plat_ms());
   }
   uint64_t ahora = plat_ms();
   ice_tiempo(pc, ahora);
   if (pc->estado == PC_DTLS) {
      if (pc->dtls && dtls_tiempo(pc->dtls) < 0) {
         fallar(pc, "el handshake DTLS no termino");
      } else if (ahora - pc->tEstado > 20000) {
         plat_udp_diag("DTLS sin terminar");
         fallar(pc, "el handshake DTLS tardo demasiado");
      }
   }
   if (pc->sctp) {
      sctp_tiempo(pc->sctp);
      if (sctp_estado(pc->sctp) == 4 && pc->estado != PC_FALLO && pc->estado != PC_CERRADA) {
         snprintf(pc->motivo, sizeof(pc->motivo), "el servidor cerro la conexion de datos (SCTP)");
         plat_log("rtc: la asociacion SCTP termino");
         cambiar_estado(pc, PC_CERRADA);
      }
      if (pc->estado == PC_SCTP && ahora - pc->tEstado > 15000) {
         fallar(pc, "la asociacion SCTP no se abrio");
      }
   }
   if (pc->srtpListo && pc->estado != PC_FALLO) {
      jitter_tiempo(pc->jitter, ahora);
      if (jitter_quiere_clave(pc->jitter)) {
         pc->pedirClave = 2; // por video perdido
      }
      if (ahora - pc->tRr >= 1000) {
         pc->tRr = ahora;
         mandar_rr(pc, ahora);
         mandar_remb(pc);
      }
      if (pc->extTwcc && ahora - pc->tw->tUltimo >= TWCC_CADA_MS) {
         pc->tw->tUltimo = ahora;
         for (int i = 0; i < 4 && twcc_mandar(pc); i++) {
         }
      }
      if (pc->pedirClave && pc->ssrcVideo && ahora - pc->tPli >= PLI_CADA_MS) {
         int porPerdida = pc->pedirClave == 2;
         pc->pedirClave = 0;
         pc->tPli = ahora;
         mandar_pli(pc);
         if (porPerdida && pc->ev.clave) {
            pc->ev.clave(pc->ev.ud);
         }
      }
   }
   if (pc->nominado && pc->estado != PC_FALLO && ahora - pc->tConsent >= 2000) {
      pc->tConsent = ahora;
      mandar_comprobacion(pc, pc->elegido, 2);
      if (ahora - pc->tUltimoConsent > 15000 && !pc->avisoConsent) {
         pc->avisoConsent = 1;
         plat_log("rtc: el servidor lleva 15 s sin contestar las comprobaciones de consentimiento");
      }
   }
   return pc->estado;
}

int pc_socket(const Pc *pc)
{
   return pc->sock;
}

int pc_sin_confirmar(const Pc *pc)
{
   return pc->sctp ? sctp_pendientes(pc->sctp) : 0;
}

int pc_enviar(Pc *pc, const char *canal, int texto, const void *d, int n)
{
   if (pc->estado != PC_LISTA || !pc->sctp) {
      return -1;
   }
   for (int i = 0; i < pc->nCanales; i++) {
      if (strcmp(pc->canales[i].etiqueta, canal) == 0) {
         static const uint8_t cero = 0;
         uint32_t ppid = texto ? (n ? 51 : 56) : (n ? 53 : 57);
         return sctp_enviar(pc->sctp, pc->canales[i].sid, ppid, n ? d : &cero, n ? n : 1);
      }
   }
   return -1;
}

void pc_simular_corte(Pc *pc, uint32_t ms)
{
   pc->cortadoHasta = plat_ms() + ms;
}

void pc_pedir_clave(Pc *pc)
{
   pc->pedirClave = 1;
}

void pc_poner_tasa(Pc *pc, uint32_t bps)
{
   pc->tasaBps = bps;
}

void pc_estad(const Pc *pc, PcEstad *e)
{
   *e = pc->estad;
   JitterEstad j;
   jitter_estad(pc->jitter, &j);
   e->cuadros = j.cuadros;
   e->tirados = j.tirados;
   e->resincronias = j.resincronias;
   e->reintentos = j.reintentos;
   e->recuperados = j.recuperados;
   e->relleno = j.relleno;
   e->rttMs = jitter_rtt(pc->jitter);
   e->sinLugar = j.sinLugar;
   e->ultimoTam = j.ultimoTam;
}

PcEstado pc_estado(const Pc *pc)
{
   return pc->estado;
}

const char *pc_motivo(const Pc *pc)
{
   return pc->motivo;
}

void pc_destruir(Pc *pc)
{
   if (!pc) {
      return;
   }
   sctp_destruir(pc->sctp);
   dtls_destruir(pc->dtls);
   if (pc->srtpListo) {
      srtp_liberar(&pc->entrada);
      srtp_liberar(&pc->salida);
   }
   jitter_destruir(pc->jitter);
   free(pc->tw);
   if (pc->sock >= 0) {
      plat_udp_cerrar(pc->sock);
   }
   free(pc);
}
