#include "stream.h"

#include "ajustes.h"
#include "idioma.h"
#include "json.h"
#include "rtc/plat.h"

#include <coreinit/mutex.h>
#include <coreinit/thread.h>
#include <coreinit/time.h>

#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PILA (256 * 1024)
// Cuadros esperando al decodificador. Cuando el Wi-Fi se atora, el video se junta y luego llega todo de golpe:
// con lugar para 24 (400 ms) el decodificador los alcanza (main.c decodifica varios por vuelta) sin tener que
// pedir un cuadro clave.
#define COLA 24
#define AU_MAX (2 * 1024 * 1024)
#define CADA_CLAVE_MS 500         // entre pedidos de cuadro clave mientras la imagen esta detenida esperandolo
#define CONGELADO_MS 250          // sin cuadros nuevos mas que esto: se anota en el registro
#define CORTE_PRUEBA_MS 10000     // lo que dura el corte de prueba (corte= en ajustes.txt): menos que los ~16 s
                                  // tras los que NVIDIA suelta a la consola, para ver que el video vuelve solo
#define ESPERA_CONEXION_MS 40000  // de arrancar al primer cuadro (el candidato del servidor llega por la senalizacion)
#define MAX_PENDIENTES 8          // candidatos remotos esperando al hilo de la conexion

// Los controles (ver entrada.h), con los tiempos de Kasumi
#define CANAL_ENTRADA "input_channel_v1"
#define CADA_MANDO_MS 16     // el estado se repite aunque no cambie, para que el servidor no lo de por viejo
#define MANDO_MIN_MS 4       // entre dos estados que si cambian
#define LATIDO_MS 2000
#define SIN_SALUDO_MS 1500   // el servidor no saluda por el canal: se usa la version 2
#define MAX_SIN_CONFIRMAR 32 // con tanto mandado sin confirmar (la red se atoro) el estado espera: el siguiente lo trae
#define EVENTOS 64           // teclas y botones del raton esperando al hilo de la conexion
#define MOVER_MIN_MS 8       // entre dos movimientos del raton (lo que se mueve entretanto se suma)
#define PULSAR_MS 40         // una tecla o un boton del raton queda apretado esto antes de lo siguiente (Kasumi: 55)

typedef struct
{
   uint8_t *datos;
   int largo, cap, clave;
} Ranura;

static Pc *sPc;
static OSThread *sHilo;
static uint8_t *sPila;
static volatile int sSalir;
static volatile StEstado sEstado;
static char sMotivo[160];

// solo el hilo de la conexion
static uint64_t sInicio, sUltimaClave, sUltimoInforme;
static uint32_t sMensajes, sCuadrosRecibidos, sAudQuitados;
// prueba de corte (corte= en ajustes.txt): a los sCorteS s del primer cuadro se corta la red; una vez por cada vez
// que se abre la app
static uint64_t sPrimerCuadro;
static int sCorteS, sCorteHecho;
// congelamientos: cuanto llego (y se perdio) entre un cuadro encolado y el siguiente
static uint64_t sUltimoEncolado;
static uint32_t sTiradosCola, sCongelados, sMsCongelado;
static uint32_t sAlEncolar[4]; // recibidos, tirados por la cola, tirados y resincronias de la red
// controles: desde cuando estan abiertos los canales, y lo ultimo mandado
static uint64_t sCanalesMs, sCanalesUs, sUltimoLatido, sUltimoMando, sUltimoAudio;
static uint32_t sMandoEnviado, sCambiosAnotados, sDesconocidos;
static int sHapticaAvisada; // ya se le dijo al servidor que el control vibra
static volatile uint32_t sUltimoCuadroMs; // plat_ms del ultimo cuadro que llego (32 bits: se lee sin candado)
static volatile int sFinServidor;         // llego exitMessage
static uint32_t sLargos;                  // SESSION_LENGTH_TIMER que llegaron por esta conexion
static uint32_t sControlAntes; // botones y gatillos (bits 16 y 17) del ultimo estado mandado
static uint32_t sMsgControl, sMsgOtros; // mensajes de control_channel y de los demas canales (para el registro)

// compartido con el hilo principal y el de red (sCola)
static OSMutex sCola;
static Ranura sRanuras[COLA];
static int sIni, sCuantos, sTomada;
static int sEsperarClave, sPedirClave;
static uint32_t sDesbordes;
static char sPendientes[MAX_PENDIENTES][160];
static int sNumPendientes;
static EnMando sMando;
static uint32_t sMandoVersion;
static StVibracion sVib;
static int sVibNueva;
static int sAvisoCodigo, sAvisoSegundos, sAvisoNuevo; // el ultimo timerNotification
static uint32_t sFaltaMs;                            // beforeEventMS del ultimo SESSION_LENGTH_TIMER
static int sFaltaNueva;
static StEstadExtra sExtra;
// teclas y botones del raton, en orden; el movimiento del raton que todavia no se mando se va sumando aparte
typedef struct
{
   uint8_t tipo, abajo; // EV_...
   uint16_t a, b, c;    // tecla: codigo virtual, scancode y modificadores; boton: cual; mover: dx y dy
} Evento;
enum
{
   EV_TECLA = 1,
   EV_BOTON,
   EV_MOVER,
};
static Evento sEventos[EVENTOS];
static int sEvIni, sEvN;
static int32_t sMovX, sMovY;
static uint64_t sUltimoMover, sPausaHasta; // solo el hilo de la conexion

static void terminar_con(const char *motivo)
{
   if (sEstado == ST_TERMINO) {
      return;
   }
   snprintf(sMotivo, sizeof(sMotivo), "%s", motivo);
   plat_log("stream: termina: %s", motivo);
   sEstado = ST_TERMINO;
}

// ---------------------------------------------------------------- eventos de la conexion (su hilo)

static void en_canales(void *ud)
{
   (void)ud;
   sCanalesMs = plat_ms();
   sCanalesUs = plat_us();
   plat_log("stream: canales de datos abiertos");
}

static int contiene(const uint8_t *d, int n, const char *s)
{
   int m = (int)strlen(s);
   for (int i = 0; i + m <= n; i++) {
      if (memcmp(d + i, s, (size_t)m) == 0) {
         return 1;
      }
   }
   return 0;
}

static void anotar_mensaje(const char *canal, int texto, const uint8_t *d, int n)
{
   if (texto) {
      plat_log("stream: <- %s (%d bytes) %.*s", canal, n, n > 300 ? 300 : n, (const char *)d);
   } else {
      char hex[3 * 24 + 1];
      int k = 0;
      for (int i = 0; i < n && i < 24; i++) {
         k += snprintf(hex + k, sizeof(hex) - (size_t)k, "%02x ", d[i]);
      }
      hex[k] = 0;
      plat_log("stream: <- %s (%d bytes, binario) %s", canal, n, hex);
   }
}

// Lo que manda el servidor por el canal de los controles: el saludo con la version y las ordenes de vibracion.
static void en_entrada(const uint8_t *d, int n)
{
   int v = sExtra.version ? 0 : en_saludo(d, n);
   if (v) {
      sExtra.version = v;
      plat_log("stream: saludo de los controles por %s a los %u ms: version %d", CANAL_ENTRADA,
               (unsigned)(plat_ms() - sCanalesMs), v);
      return;
   }
   int mando;
   uint16_t fuerte, debil;
   if (en_vibracion(d, n, &mando, &fuerte, &debil)) {
      sExtra.vibraciones++;
      if (sExtra.vibraciones <= 5 || sExtra.vibraciones % 100 == 0) {
         plat_log("stream: vibracion %u: mando %d, motor grande %u, chico %u", (unsigned)sExtra.vibraciones, mando,
                  (unsigned)fuerte, (unsigned)debil);
      }
      // la consola es un solo mando para el juego: cualquier orden es para el
      OSLockMutex(&sCola);
      sVib.fuerte = fuerte;
      sVib.debil = debil;
      sVibNueva = 1;
      OSUnlockMutex(&sCola);
      return;
   }
   if (++sDesconocidos <= 10 || sDesconocidos % 100 == 0) {
      anotar_mensaje(CANAL_ENTRADA, 0, d, n);
   }
}

// SESSION_LENGTH_TIMER llega dentro de customMessage (otro JSON en texto) y su "data" (otro JSON en texto) trae
// messageType, tracingData y timerData. En la consola (10 dic 2026, cuenta gratis) timerData fue {timerType DEFAULT,
// presentDurationMS 0, beforeEventMS 3599892} a los 7 s de darse el servidor: beforeEventMS es lo que le falta a la
// sesion. Eso pasa a la pantalla (stream_tomar_falta). Al registro: el primero con todo lo sencillo de "data" (sin
// tracingData, que son identificadores; en pedazos de 400 letras, el registro de la consola corta en 512) y los
// siguientes, hasta 10, en corto.
static void leer_largo(const Json *j)
{
   const char *cm = json_texto(j, "customMessage");
   Json *dentro = cm ? json_leer(cm) : NULL;
   const Json *o = dentro ? dentro : j;
   Json *dc = json_campo(o, "data");
   Json *dj = dc && dc->tipo == JSON_TEXTO ? json_leer(dc->texto) : NULL;
   const Json *d = dj ? dj : dc && dc->tipo == JSON_OBJETO ? dc : o;
   const Json *td = json_campo(d, "timerData");
   double falta = json_numero(td, "beforeEventMS", -1.0);
   if (!sLargos++) {
      char l[1600];
      json_resumen(d, "tracingData", l, sizeof(l));
      int largo = (int)strlen(l), partes = (largo + 399) / 400;
      if (partes <= 1) {
         plat_log("stream: SESSION_LENGTH_TIMER%s: %s", d == o ? " (sin data)" : "",
                  largo ? l : "(vacio o no se pudo leer)");
      }
      for (int i = 0; partes > 1 && i < partes; i++) {
         plat_log("stream: SESSION_LENGTH_TIMER (%d/%d): %.400s", i + 1, partes, l + i * 400);
      }
   } else if (sLargos <= 10) {
      const char *tipo = json_texto(td, "timerType");
      plat_log("stream: SESSION_LENGTH_TIMER %u: %s, beforeEventMS %.0f, presentDurationMS %.0f", (unsigned)sLargos,
               tipo ? tipo : "?", falta, json_numero(td, "presentDurationMS", -1.0));
   }
   if (falta >= 0.0 && falta < 4e9) {
      OSLockMutex(&sCola);
      sFaltaMs = (uint32_t)falta;
      sFaltaNueva = 1;
      OSUnlockMutex(&sCola);
   }
   json_liberar(dj);
   json_liberar(dentro);
}

// Lo que importa de control_channel (JSON): el fin de la partida que decide el servidor (exitMessage: no es que
// se perdio la conexion), los avisos del tiempo (timerNotification, en las dos formas que se conocen:
// {"timerNotification":{"code","secondsLeft"}} como la lee CloudNow y {"type":"timerNotification","code",
// "secondsLeft"} como OpenNOW-Vita) y SESSION_LENGTH_TIMER (lo que le falta a la sesion).
static void en_control(const uint8_t *d, int n)
{
   int fin = contiene(d, n, "exitMessage");
   int tiempo = contiene(d, n, "timerNotification");
   int largo = contiene(d, n, "SESSION_LENGTH_TIMER");
   if (!fin && !tiempo && !largo) {
      return;
   }
   char *t = malloc((size_t)n + 1);
   if (!t) {
      return;
   }
   memcpy(t, d, (size_t)n);
   t[n] = 0;
   Json *j = json_leer(t);
   if (fin && json_campo(j, "exitMessage")) {
      sFinServidor = 1;
      plat_log("stream: el servidor termino la partida (exitMessage)");
   }
   if (tiempo) {
      Json *a = json_campo(j, "timerNotification");
      if (!a || a->tipo != JSON_OBJETO) {
         const char *tipo = json_texto(j, "type");
         a = tipo && strcmp(tipo, "timerNotification") == 0 ? j : NULL;
      }
      if (a) {
         double s = json_numero(a, "secondsLeft", -1.0);
         int codigo = (int)json_numero(a, "code", 0.0);
         int seg = s >= 0.0 && s < 1e7 ? (int)s : -1;
         plat_log("stream: aviso del tiempo de GeForce NOW: codigo %d, quedan %d s", codigo, seg);
         OSLockMutex(&sCola);
         sAvisoCodigo = codigo;
         sAvisoSegundos = seg;
         sAvisoNuevo = 1;
         OSUnlockMutex(&sCola);
      }
   }
   if (largo) {
      leer_largo(j);
   }
   json_liberar(j);
   free(t);
}

static void en_mensaje(void *ud, const char *canal, int texto, const uint8_t *d, int n)
{
   (void)ud;
   sMensajes++;
   if (!texto && strcmp(canal, CANAL_ENTRADA) == 0) {
      en_entrada(d, n);
      return;
   }
   if (texto && strcmp(canal, "control_channel") == 0) {
      en_control(d, n);
   }
   // control_channel manda unos 40 mensajes al empezar: al registro van los primeros y luego uno de cada 200, mas
   // los avisos del tiempo que queda (para la fase 4)
   uint32_t k = strcmp(canal, "control_channel") == 0 ? ++sMsgControl : ++sMsgOtros;
   if (k <= 8 || k % 200 == 0 || (texto && (contiene(d, n, "timerNotification") || contiene(d, n, "exitMessage")))) {
      anotar_mensaje(canal, texto, d, n);
   }
}

static void en_audio(void *ud, const uint8_t *rtp, int n)
{
   (void)ud;
   audio_rtp(rtp, n);
}

// NVIDIA pone el AUD (delimitador de cuadro, NAL 9) al FINAL de cada cuadro, no al principio. Se quita para que el
// decodificador reciba cada cuadro como siempre (un AUD al final anuncia otro cuadro que no viene en este bufer).
static int sin_aud_final(const uint8_t *au, int n)
{
   // el AUD son 2 bytes (cabecera 0x09 y el tipo de cuadro) despues de 00 00 01 o 00 00 00 01
   if (n >= 6 && !au[n - 6] && !au[n - 5] && !au[n - 4] && au[n - 3] == 1 && (au[n - 2] & 0x1F) == 9) {
      sAudQuitados++;
      return n - 6;
   }
   if (n >= 5 && !au[n - 5] && !au[n - 4] && au[n - 3] == 1 && (au[n - 2] & 0x1F) == 9) {
      sAudQuitados++;
      return n - 5;
   }
   return n;
}

// Despues de un hueco largo sin cuadros nuevos, anota en el registro cuanto duro y por que: si del servidor no
// llego nada, la red se detuvo (el Wi-Fi); si llegaron y se tiraron, fue la espera de un cuadro clave.
static void anotar_congelado(void)
{
   uint64_t ahora = plat_ms();
   PcEstad s;
   pc_estad(sPc, &s);
   // el cuadro de ahora no cuenta como llegado durante el hueco
   uint32_t ahoraCuentas[4] = {sCuadrosRecibidos - 1, sTiradosCola, s.tirados, s.resincronias};
   if (sUltimoEncolado && ahora - sUltimoEncolado > CONGELADO_MS) {
      uint32_t ms = (uint32_t)(ahora - sUltimoEncolado);
      sCongelados++;
      sMsCongelado += ms;
      plat_log("video: %u ms sin imagen nueva | del servidor llegaron %u cuadros (%u tirados esperando un cuadro "
               "clave); en la red se perdieron %u y se tiraron %u mas esperando un cuadro clave",
               (unsigned)ms, (unsigned)(ahoraCuentas[0] - sAlEncolar[0]), (unsigned)(ahoraCuentas[1] - sAlEncolar[1]),
               (unsigned)(ahoraCuentas[2] - sAlEncolar[2]), (unsigned)(ahoraCuentas[3] - sAlEncolar[3]));
   }
   sUltimoEncolado = ahora;
   memcpy(sAlEncolar, ahoraCuentas, sizeof(sAlEncolar));
   sAlEncolar[0] = sCuadrosRecibidos;
}

static void en_video(void *ud, const uint8_t *au, int n, int clave)
{
   (void)ud;
   n = sin_aud_final(au, n);
   if (n <= 0) {
      return;
   }
   if (!sCuadrosRecibidos++) {
      sPrimerCuadro = plat_ms();
   }
   sUltimoCuadroMs = (uint32_t)plat_ms();
   if (sCuadrosRecibidos == 1) {
      plat_log("stream: primer cuadro a los %.1f s: %d bytes, %s", (double)(plat_ms() - sInicio) / 1000.0, n,
               clave ? "IDR" : "no IDR");
   }
   if (n > AU_MAX) {
      return;
   }
   int lleno = 0, encolado = 0;
   OSLockMutex(&sCola);
   if (sEsperarClave && clave) {
      sEsperarClave = 0;
   }
   if (sEsperarClave) {
      sTiradosCola++;
   } else {
      if (sCuantos == COLA) {
         // ni alcanzandolos: este cuadro no cabe y sin el los que siguen saldrian mal. Lo que espera en la cola ya
         // es viejo (se tira, menos el que se esta decodificando) y se pide un IDR; hilo() lo vuelve a pedir
         // mientras no llegue.
         sDesbordes++;
         sTiradosCola += (uint32_t)(sCuantos - sTomada) + 1;
         sCuantos = sTomada;
         sEsperarClave = 1;
         lleno = 1;
      } else {
         Ranura *r = &sRanuras[(sIni + sCuantos) % COLA];
         if (r->cap < n) {
            uint8_t *nuevo = memalign(0x40, (size_t)n + 65536);
            if (nuevo) {
               free(r->datos);
               r->datos = nuevo;
               r->cap = n + 65536;
            }
         }
         if (r->cap >= n) {
            memcpy(r->datos, au, (size_t)n);
            r->largo = n;
            r->clave = clave;
            sCuantos++;
            encolado = 1;
         }
      }
   }
   OSUnlockMutex(&sCola);
   if (lleno) {
      plat_log("stream: la cola de cuadros se lleno (%d); se tira y se pide un cuadro clave", COLA);
   }
   if (encolado) {
      anotar_congelado();
   }
   if (sEstado == ST_CONECTANDO) {
      sEstado = ST_JUGANDO;
   }
}

// ---------------------------------------------------------------- los controles

static const char *botones_texto(uint16_t b, char *o, int max)
{
   static const char *NOMBRES[16] = {"arriba", "abajo", "izq", "der", "Menu", "Vista", "LS", "RS",
                                     "LB",     "RB",    "Guia", "?",  "A",    "B",     "X",  "Y"};
   int k = 0;
   o[0] = 0;
   for (int i = 0; i < 16; i++) {
      if (b & (1u << i)) {
         k += snprintf(o + k, (size_t)(max - k), "%s%s", k ? "+" : "", NOMBRES[i]);
         if (k >= max) {
            break;
         }
      }
   }
   return k ? o : "nada";
}

// El latido y el estado del control: en cuanto cambia (con MANDO_MIN_MS entre uno y otro) y cada CADA_MANDO_MS
// aunque no cambie. Todo por input_channel_v1, que es confiable: si la red se atora, lo mandado se junta esperando
// confirmacion y ahi el estado espera (el siguiente lleva lo mas nuevo), como Kasumi, que lo manda "con perdida".
static void mandar_entrada(uint64_t ahora)
{
   if (!sCanalesMs) {
      return;
   }
   if (!sExtra.version) {
      if (ahora - sCanalesMs < SIN_SALUDO_MS) {
         return;
      }
      sExtra.version = 2;
      plat_log("stream: el servidor no saludo por %s en %d ms: los controles van con la version 2", CANAL_ENTRADA,
               SIN_SALUDO_MS);
   }
   if (!sHapticaAvisada) {
      // el servidor no manda vibracion hasta que se le dice que el control vibra (CloudNow); una vez basta
      uint8_t h[EN_MAX];
      int n = en_haptica(1, plat_us() - sCanalesUs, sExtra.version, h);
      if (pc_enviar(sPc, CANAL_ENTRADA, 0, h, n) >= 0) {
         sHapticaAvisada = 1;
         plat_log("stream: se le dice al servidor que el control vibra (%d bytes por %s)", n, CANAL_ENTRADA);
      }
   }
   if (ahora - sUltimoLatido >= LATIDO_MS) {
      uint8_t l[4];
      pc_enviar(sPc, CANAL_ENTRADA, 0, l, en_latido(l));
      sUltimoLatido = ahora;
   }
   EnMando m;
   uint32_t v;
   OSLockMutex(&sCola);
   m = sMando;
   v = sMandoVersion;
   OSUnlockMutex(&sCola);
   uint64_t desde = ahora - sUltimoMando;
   if (desde < (v == sMandoEnviado ? CADA_MANDO_MS : MANDO_MIN_MS)) {
      return;
   }
   sUltimoMando = ahora;
   if (pc_sin_confirmar(sPc) > MAX_SIN_CONFIRMAR) {
      sExtra.saltados++;
      return;
   }
   uint8_t b[EN_MAX];
   int n = en_mando(&m, plat_us() - sCanalesUs, sExtra.version, b);
   if (pc_enviar(sPc, CANAL_ENTRADA, 0, b, n) < 0) {
      return;
   }
   sExtra.informes++;
   sMandoEnviado = v;
   // al registro: el primero y los primeros cambios de botones o gatillos (las palancas no: serian demasiados)
   uint32_t control = m.botones | (m.lt > 127 ? 0x10000u : 0) | (m.rt > 127 ? 0x20000u : 0);
   if (sExtra.informes == 1 || (control != sControlAntes && sCambiosAnotados < 30)) {
      char t[96];
      if (sExtra.informes > 1) {
         sCambiosAnotados++;
      }
      plat_log("stream: control (informe %u, %d bytes): %s%s%s, palancas %d/%d %d/%d", (unsigned)sExtra.informes, n,
               botones_texto(m.botones, t, sizeof(t)), m.lt > 127 ? " +LT" : "", m.rt > 127 ? " +RT" : "", m.lx,
               m.ly, m.rx, m.ry);
   }
   sControlAntes = control;
}

// Lo que el raton puede moverse en un mensaje, con el signo.
static int paso_raton(int v)
{
   return v < -EN_RATON_MAX_PASO ? -EN_RATON_MAX_PASO : v > EN_RATON_MAX_PASO ? EN_RATON_MAX_PASO : v;
}

// Las teclas y los botones del raton salen en el orden en que llegaron, siempre (por el canal confiable); el
// movimiento sumado sale cada MOVER_MIN_MS si lo mandado ya se confirmo (si no, se sigue sumando: no se pierde).
// Despues de apretar algo se espera PULSAR_MS: si se suelta en el mismo milisegundo, hay juegos que no lo ven.
// En el registro solo se cuentan: las teclas pueden ser una contrasena.
static void mandar_eventos(uint64_t ahora)
{
   if (ahora < sPausaHasta) {
      return;
   }
   for (int k = 0; k < 16; k++) {
      Evento e;
      int hay = 0;
      OSLockMutex(&sCola);
      if (sEvN > 0) {
         e = sEventos[sEvIni];
         sEvIni = (sEvIni + 1) % EVENTOS;
         sEvN--;
         hay = 1;
      } else if ((sMovX || sMovY) && ahora - sUltimoMover >= MOVER_MIN_MS
                 && pc_sin_confirmar(sPc) <= MAX_SIN_CONFIRMAR) {
         int dx = paso_raton(sMovX);
         int dy = paso_raton(sMovY);
         sMovX -= dx;
         sMovY -= dy;
         e = (Evento){.tipo = EV_MOVER, .a = (uint16_t)(int16_t)dx, .b = (uint16_t)(int16_t)dy};
         sUltimoMover = ahora;
         hay = 1;
      }
      OSUnlockMutex(&sCola);
      if (!hay) {
         return;
      }
      uint8_t b[EN_MAX];
      uint64_t us = plat_us() - sCanalesUs;
      int n = 0;
      switch (e.tipo) {
      case EV_TECLA:
         n = en_tecla(e.a, e.b, e.c, e.abajo, us, sExtra.version, b);
         if (e.abajo && sExtra.teclas++ == 0) {
            plat_log("stream: primera tecla del teclado en pantalla");
         }
         break;
      case EV_BOTON:
         n = en_raton_boton(e.a, e.abajo, us, sExtra.version, b);
         if (e.abajo && sExtra.clics++ < 5) {
            plat_log("stream: clic %s del raton", e.a == EN_RATON_DER ? "derecho" : "izquierdo");
         }
         break;
      default:
         n = en_raton_mover((int16_t)e.a, (int16_t)e.b, us, sExtra.version, b);
         if (sExtra.movimientos++ == 0) {
            plat_log("stream: primer movimiento del raton (%d, %d)", (int16_t)e.a, (int16_t)e.b);
         }
         break;
      }
      pc_enviar(sPc, CANAL_ENTRADA, 0, b, n);
      if (e.tipo != EV_MOVER && e.abajo) {
         sPausaHasta = ahora + PULSAR_MS;
         return;
      }
   }
}

// ---------------------------------------------------------------- el hilo de la conexion

// lo que habia en el informe anterior; hilo() lo pone en cero en cada partida (los contadores de Pc empiezan de 0)
static uint64_t sBytesAntes, sTAntes;
static uint32_t sCuadrosAntes;

static void informe(uint64_t ahora)
{
   PcEstad s;
   pc_estad(sPc, &s);
   double seg = ahora > sTAntes ? (double)(ahora - sTAntes) / 1000.0 : 1.0;
   plat_log("stream: %s | %.0f kbps, %.1f fps | paq %u, tirados %u, resinc %u, NACK %u (reint %u, recup %u, "
            "rtt %u ms), RTX %u (relleno %u), PLI %u, relleno %u, transport-cc %u, SRTP malos %u, desbordes %u, "
            "cola %d, congelados %u (%u ms), AUD quitados %u",
            pc_estado_texto(pc_estado(sPc)), (double)(s.bytesVideo - sBytesAntes) * 8.0 / 1000.0 / seg,
            (double)(s.cuadros - sCuadrosAntes) / seg, (unsigned)s.paqVideo, (unsigned)s.tirados,
            (unsigned)s.resincronias, (unsigned)s.nacks, (unsigned)s.reintentos, (unsigned)s.recuperados,
            (unsigned)s.rttMs, (unsigned)s.rtx, (unsigned)s.rtxRelleno, (unsigned)s.plis, (unsigned)s.relleno,
            (unsigned)s.twcc, (unsigned)s.srtpMalos, (unsigned)sDesbordes, sCuantos, (unsigned)sCongelados,
            (unsigned)sMsCongelado, (unsigned)sAudQuitados);
   AudioEstad a;
   OSLockMutex(&sCola);
   a = sExtra.audio;
   OSUnlockMutex(&sCola);
   plat_log("audio: %s | paq %u, perdidos %u (inventados %u, FEC %u), tarde %u, errores %u, sin audio %u, "
            "recortado %u ms, ajuste de reloj %d, colchon %u ms, opus %u us por cuadro | controles: version %d, "
            "%u informes (%u esperaron), %u vibraciones",
            a.activo ? "tocando" : "callado", (unsigned)a.paquetes, (unsigned)a.perdidos, (unsigned)a.ocultados,
            (unsigned)a.fec, (unsigned)a.tarde, (unsigned)a.errores, (unsigned)a.vacios, (unsigned)a.recortesMs,
            (int)a.ajuste, (unsigned)a.profundidadMs, (unsigned)a.decodificarUs, sExtra.version,
            (unsigned)sExtra.informes, (unsigned)sExtra.saltados, (unsigned)sExtra.vibraciones);
   sBytesAntes = s.bytesVideo;
   sCuadrosAntes = s.cuadros;
   sTAntes = ahora;
}

// Los candidatos que llegaron por la senalizacion mientras el hilo corre.
static void tomar_pendientes(void)
{
   char l[MAX_PENDIENTES][160];
   int n;
   OSLockMutex(&sCola);
   n = sNumPendientes;
   memcpy(l, sPendientes, sizeof(l[0]) * (size_t)n);
   sNumPendientes = 0;
   OSUnlockMutex(&sCola);
   for (int i = 0; i < n; i++) {
      if (pc_candidato(sPc, l[i]) < 0) {
         plat_log("stream: candidato remoto que no sirve: %s", l[i]);
      }
   }
}

static int hilo(int argc, void *argv)
{
   (void)argc;
   (void)argv;
   sInicio = sUltimoInforme = sTAntes = plat_ms();
   sBytesAntes = 0;
   sCuadrosAntes = 0;
   audio_iniciar(); // en este hilo: audio_rtp llega desde pc_paso
   while (!sSalir) {
      tomar_pendientes();
      int e = pc_paso(sPc, 2);
      audio_paso();
      uint64_t ahora = plat_ms();
      if (sCorteS && !sCorteHecho && sPrimerCuadro && ahora - sPrimerCuadro >= (uint64_t)sCorteS * 1000) {
         sCorteHecho = 1;
         plat_log("stream: PRUEBA (corte=%d en ajustes.txt): la red se corta %d s, como si se cayera el Wi-Fi",
                  sCorteS, CORTE_PRUEBA_MS / 1000);
         pc_simular_corte(sPc, CORTE_PRUEBA_MS);
      }
      if (ahora - sUltimoAudio >= 1000) {
         // los numeros del audio, cada segundo (audio_estad saca promedios desde la llamada anterior)
         AudioEstad a;
         audio_estad(&a);
         OSLockMutex(&sCola);
         sExtra.audio = a;
         OSUnlockMutex(&sCola);
         sUltimoAudio = ahora;
      }
      if (e == PC_FALLO || e == PC_CERRADA) {
         char m[160];
         snprintf(m, sizeof(m), T("Se perdió la conexión: %s"), pc_motivo(sPc)[0] ? pc_motivo(sPc) : pc_estado_texto(e));
         terminar_con(m);
      }
      if (sEstado == ST_TERMINO) {
         // se queda vivo (sin hacer nada) hasta que el hilo de red llame stream_terminar
         audio_terminar();
         OSSleepTicks(OSMillisecondsToTicks(20));
         continue;
      }
      if (sEstado == ST_CONECTANDO && ahora - sInicio > ESPERA_CONEXION_MS) {
         char m[160];
         snprintf(m, sizeof(m), T("El video no llegó en %d s (la conexión quedó en %s)"), ESPERA_CONEXION_MS / 1000,
                  pc_estado_texto(e));
         terminar_con(m);
         continue;
      }
      if (e == PC_LISTA) {
         mandar_entrada(ahora);
         if (sExtra.version) {
            mandar_eventos(ahora);
         }
      }
      OSLockMutex(&sCola);
      int delDecodificador = sPedirClave;
      int esperando = sEsperarClave;
      OSUnlockMutex(&sCola);
      // Mientras se espera un IDR (la cola se lleno o el decodificador fallo) la imagen esta detenida: se pide (PLI)
      // y, si no llega, se vuelve a pedir. (pc.c manda como mucho un PLI cada 300 ms.)
      if (esperando && sCuadrosRecibidos && ahora - sUltimaClave >= CADA_CLAVE_MS) {
         OSLockMutex(&sCola);
         sPedirClave = 0;
         OSUnlockMutex(&sCola);
         if (delDecodificador) {
            plat_log("stream: el decodificador pidio un cuadro clave");
         }
         sUltimaClave = ahora;
         pc_pedir_clave(sPc);
      }
      if (ahora - sUltimoInforme >= 5000) {
         sUltimoInforme = ahora;
         informe(ahora);
      }
   }
   audio_terminar();
   return 0;
}

// ---------------------------------------------------------------- API (hilo de red)

void stream_iniciar(void)
{
   OSInitMutex(&sCola);
}

int stream_crear(const char *oferta, const PcOpciones *op, char *respuesta, int max)
{
   stream_terminar();
   sSalir = 0;
   sMensajes = sCuadrosRecibidos = sAudQuitados = 0;
   sPrimerCuadro = 0;
   sCorteS = ajustes_corte();
   sUltimoEncolado = 0;
   sTiradosCola = sCongelados = sMsCongelado = 0;
   memset(sAlEncolar, 0, sizeof(sAlEncolar));
   sUltimaClave = 0;
   sMotivo[0] = 0;
   sCanalesMs = sCanalesUs = sUltimoLatido = sUltimoMando = sUltimoAudio = 0;
   sMandoEnviado = sCambiosAnotados = sDesconocidos = sControlAntes = 0;
   sHapticaAvisada = 0;
   sUltimoCuadroMs = (uint32_t)plat_ms();
   sFinServidor = 0;
   sLargos = 0;
   sMsgControl = sMsgOtros = 0;
   OSLockMutex(&sCola);
   sIni = sCuantos = sTomada = 0;
   sEsperarClave = 1; // hasta el primer IDR
   sPedirClave = 0;
   sDesbordes = 0;
   sNumPendientes = 0;
   memset(&sMando, 0, sizeof(sMando));
   sMandoVersion = 1; // distinto de sMandoEnviado: el primer estado (todo suelto) sale en cuanto se pueda
   memset(&sVib, 0, sizeof(sVib));
   sVibNueva = 0;
   sAvisoNuevo = 0;
   sFaltaNueva = 0;
   memset(&sExtra, 0, sizeof(sExtra));
   sEvIni = sEvN = 0;
   sMovX = sMovY = 0;
   sUltimoMover = sPausaHasta = 0;
   OSUnlockMutex(&sCola);

   // Los canales que abre el cliente web (el servidor abre control_channel y remote_trace_channel). El de entrada
   // parcialmente confiable se anuncia como tal (300 ms, lo que pide NVIDIA si la oferta no dice otra cosa), pero el
   // control va por el confiable, como en Kasumi.
   const char *umbral = strstr(oferta, "a=ri.partialReliableThresholdMs:");
   uint32_t ms = umbral ? (uint32_t)strtoul(umbral + 32, NULL, 0) : 0;
   PcCanal canales[] = {{CANAL_ENTRADA, "", 0, PC_CANAL_CONFIABLE, 0},
                        {"input_channel_partially_reliable", "", 2, PC_CANAL_PARCIAL_TIEMPO_D,
                         ms > 0 && ms <= 5000 ? ms : 300}};
   PcEventos ev = {.video = en_video, .audio = en_audio, .mensaje = en_mensaje, .canales = en_canales};
   sPc = pc_crear(&ev, canales, 2);
   if (!sPc) {
      return -1;
   }
   if (pc_responder(sPc, oferta, op, respuesta, max) < 0) {
      pc_destruir(sPc);
      sPc = NULL;
      return -1;
   }
   sEstado = ST_CONECTANDO;
   return 0;
}

int stream_candidatos(char (*lineas)[160], int max)
{
   return sPc ? pc_candidatos(sPc, lineas, max) : 0;
}

const char *stream_ufrag(void)
{
   return sPc ? pc_ufrag(sPc) : "";
}

const char *stream_pwd(void)
{
   return sPc ? pc_pwd(sPc) : "";
}

void stream_candidato(const char *linea)
{
   if (!sPc) {
      return;
   }
   if (!sHilo) {
      pc_candidato(sPc, linea); // todavia no hay otro hilo usando la conexion
      return;
   }
   OSLockMutex(&sCola);
   if (sNumPendientes < MAX_PENDIENTES) {
      snprintf(sPendientes[sNumPendientes++], 160, "%s", linea);
   }
   OSUnlockMutex(&sCola);
}

int stream_arrancar(void)
{
   if (!sPc || sHilo) {
      return -1;
   }
   sHilo = memalign(16, sizeof(OSThread));
   sPila = memalign(16, PILA);
   if (!sHilo || !sPila) {
      free(sHilo);
      free(sPila);
      sHilo = NULL;
      sPila = NULL;
      return -1;
   }
   memset(sHilo, 0, sizeof(OSThread));
   pc_arrancar(sPc);
   // nucleo 0: el 1 dibuja y decodifica, el 2 hace las peticiones HTTPS y la senalizacion
   if (!OSCreateThread(sHilo, hilo, 0, NULL, sPila + PILA, PILA, 10, OS_THREAD_ATTRIB_AFFINITY_CPU0)) {
      free(sHilo);
      free(sPila);
      sHilo = NULL;
      sPila = NULL;
      return -1;
   }
   OSSetThreadName(sHilo, "UForce stream");
   OSResumeThread(sHilo);
   return 0;
}

void stream_terminar(void)
{
   if (sHilo) {
      sSalir = 1;
      int r = 0;
      OSJoinThread(sHilo, &r);
      free(sHilo);
      free(sPila);
      sHilo = NULL;
      sPila = NULL;
   }
   if (sPc) {
      // stream_estad (hilo principal) lee sPc con el candado: que ya no la vea antes de liberarla
      OSLockMutex(&sCola);
      Pc *pc = sPc;
      sPc = NULL;
      OSUnlockMutex(&sCola);
      PcEstad s;
      pc_estad(pc, &s);
      plat_log("stream: fin: %u cuadros, %u tirados, %u NACK, %u RTX, %u PLI, %u transport-cc, %u desbordes de la "
               "cola, %u congelados de mas de %d ms (%u ms en total)",
               (unsigned)s.cuadros, (unsigned)s.tirados, (unsigned)s.nacks, (unsigned)s.rtx, (unsigned)s.plis,
               (unsigned)s.twcc, (unsigned)sDesbordes, (unsigned)sCongelados, CONGELADO_MS, (unsigned)sMsCongelado);
      plat_log("stream: fin: audio %u paquetes (%u perdidos); controles version %d, %u informes (%u esperaron), %u "
               "vibraciones, %u mensajes desconocidos por %s; %u teclas, %u clics, %u movimientos del raton",
               (unsigned)sExtra.audio.paquetes, (unsigned)sExtra.audio.perdidos, sExtra.version,
               (unsigned)sExtra.informes, (unsigned)sExtra.saltados, (unsigned)sExtra.vibraciones,
               (unsigned)sDesconocidos, CANAL_ENTRADA, (unsigned)sExtra.teclas, (unsigned)sExtra.clics,
               (unsigned)sExtra.movimientos);
      pc_destruir(pc);
   }
   sEstado = ST_NADA;
}

// ---------------------------------------------------------------- API (otros hilos)

StEstado stream_estado(char *motivo, int max)
{
   StEstado e = sEstado;
   if (motivo && max > 0) {
      snprintf(motivo, (size_t)max, "%s", e == ST_TERMINO ? sMotivo : "");
   }
   return e;
}

void stream_estad(PcEstad *e, uint32_t *encolados, uint32_t *desbordes)
{
   OSLockMutex(&sCola);
   if (sPc) {
      pc_estad(sPc, e); // numeros que pueden ir a medio cambiar: solo se muestran
   } else {
      memset(e, 0, sizeof(*e));
   }
   OSUnlockMutex(&sCola);
   *encolados = (uint32_t)sCuantos;
   *desbordes = sDesbordes;
}

void stream_salud(StSalud *s)
{
   s->sinVideoMs = (uint32_t)plat_ms() - sUltimoCuadroMs;
   s->finServidor = sFinServidor;
}

int stream_tomar_aviso_tiempo(int *codigo, int *segundos)
{
   OSLockMutex(&sCola);
   int hay = sAvisoNuevo;
   if (hay) {
      *codigo = sAvisoCodigo;
      *segundos = sAvisoSegundos;
      sAvisoNuevo = 0;
   }
   OSUnlockMutex(&sCola);
   return hay;
}

int stream_tomar_falta(uint32_t *ms)
{
   OSLockMutex(&sCola);
   int hay = sFaltaNueva;
   if (hay) {
      *ms = sFaltaMs;
      sFaltaNueva = 0;
   }
   OSUnlockMutex(&sCola);
   return hay;
}

int stream_tomar_cuadro(StCuadro *c)
{
   int hay = 0;
   OSLockMutex(&sCola);
   if (!sTomada && sCuantos > 0) {
      Ranura *r = &sRanuras[sIni];
      c->datos = r->datos;
      c->largo = r->largo;
      c->clave = r->clave;
      sTomada = 1;
      hay = 1;
   }
   OSUnlockMutex(&sCola);
   return hay;
}

void stream_soltar_cuadro(void)
{
   OSLockMutex(&sCola);
   if (sTomada) {
      sTomada = 0;
      sIni = (sIni + 1) % COLA;
      sCuantos--;
   }
   OSUnlockMutex(&sCola);
}

void stream_pedir_clave(void)
{
   OSLockMutex(&sCola);
   // lo que hay en la cola depende del cuadro que fallo: se tira (menos el que se esta leyendo, que esta en sIni)
   // y se espera un IDR
   sCuantos = sTomada;
   sEsperarClave = 1;
   sPedirClave = 1;
   OSUnlockMutex(&sCola);
}

void stream_mando(const EnMando *m)
{
   OSLockMutex(&sCola);
   if (memcmp(&sMando, m, sizeof(*m)) != 0) {
      sMando = *m;
      sMandoVersion++;
   }
   OSUnlockMutex(&sCola);
}

int stream_tomar_vibracion(StVibracion *v)
{
   OSLockMutex(&sCola);
   int hay = sVibNueva;
   if (hay) {
      *v = sVib;
      sVibNueva = 0;
   }
   OSUnlockMutex(&sCola);
   return hay;
}

void stream_estad_extra(StEstadExtra *e)
{
   OSLockMutex(&sCola);
   *e = sExtra; // los contadores del hilo de la conexion pueden ir a medio cambiar: solo se muestran
   OSUnlockMutex(&sCola);
}

// Lo que se mueva antes de una tecla o un clic sale antes que ellos.
static void encolar(Evento e)
{
   while ((sMovX || sMovY) && sEvN < EVENTOS) {
      int dx = paso_raton(sMovX);
      int dy = paso_raton(sMovY);
      sEventos[(sEvIni + sEvN++) % EVENTOS] =
         (Evento){.tipo = EV_MOVER, .a = (uint16_t)(int16_t)dx, .b = (uint16_t)(int16_t)dy};
      sMovX -= dx;
      sMovY -= dy;
   }
   sMovX = sMovY = 0;
   if (sEvN < EVENTOS) {
      sEventos[(sEvIni + sEvN++) % EVENTOS] = e;
   } else {
      sExtra.eventosPerdidos++;
   }
}

void stream_tecla(uint16_t vk, uint16_t scan, uint16_t mods)
{
   OSLockMutex(&sCola);
   encolar((Evento){.tipo = EV_TECLA, .abajo = 1, .a = vk, .b = scan, .c = mods});
   encolar((Evento){.tipo = EV_TECLA, .abajo = 0, .a = vk, .b = scan, .c = mods});
   OSUnlockMutex(&sCola);
}

void stream_raton_boton(int boton, int abajo)
{
   OSLockMutex(&sCola);
   encolar((Evento){.tipo = EV_BOTON, .abajo = (uint8_t)abajo, .a = (uint16_t)boton});
   OSUnlockMutex(&sCola);
}

void stream_raton_mover(int dx, int dy)
{
   OSLockMutex(&sCola);
   // con un tope, por si el hilo de la conexion no los esta mandando
   if (sMovX + dx >= -30000 && sMovX + dx <= 30000 && sMovY + dy >= -30000 && sMovY + dy <= 30000) {
      sMovX += dx;
      sMovY += dy;
   }
   OSUnlockMutex(&sCola);
}
