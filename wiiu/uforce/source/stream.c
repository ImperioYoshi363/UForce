#include "stream.h"

#include "idioma.h"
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
#define ESPERA_CONEXION_MS 40000  // de arrancar al primer cuadro (el candidato del servidor llega por la senalizacion)
#define MAX_PENDIENTES 8          // candidatos remotos esperando al hilo de la conexion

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
// congelamientos: cuanto llego (y se perdio) entre un cuadro encolado y el siguiente
static uint64_t sUltimoEncolado;
static uint32_t sTiradosCola, sCongelados, sMsCongelado;
static uint32_t sAlEncolar[4]; // recibidos, tirados por la cola, tirados y resincronias de la red

// compartido con el hilo principal y el de red (sCola)
static OSMutex sCola;
static Ranura sRanuras[COLA];
static int sIni, sCuantos, sTomada;
static int sEsperarClave, sPedirClave;
static uint32_t sDesbordes;
static char sPendientes[MAX_PENDIENTES][160];
static int sNumPendientes;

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
   plat_log("stream: canales de datos abiertos");
}

static void en_mensaje(void *ud, const char *canal, int texto, const uint8_t *d, int n)
{
   (void)ud;
   sMensajes++;
   if (sMensajes > 40 && sMensajes % 100 != 0) {
      return;
   }
   if (texto) {
      plat_log("stream: <- %s (%d bytes) %.*s", canal, n, n > 300 ? 300 : n, (const char *)d);
   } else {
      char hex[3 * 16 + 1];
      int k = 0;
      for (int i = 0; i < n && i < 16; i++) {
         k += snprintf(hex + k, sizeof(hex) - (size_t)k, "%02x ", d[i]);
      }
      hex[k] = 0;
      plat_log("stream: <- %s (%d bytes, binario) %s", canal, n, hex);
   }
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
   sCuadrosRecibidos++;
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
   while (!sSalir) {
      tomar_pendientes();
      int e = pc_paso(sPc, 2);
      uint64_t ahora = plat_ms();
      if (e == PC_FALLO || e == PC_CERRADA) {
         char m[160];
         snprintf(m, sizeof(m), T("Se perdió la conexión: %s"), pc_motivo(sPc)[0] ? pc_motivo(sPc) : pc_estado_texto(e));
         terminar_con(m);
      }
      if (sEstado == ST_TERMINO) {
         // se queda vivo (sin hacer nada) hasta que el hilo de red llame stream_terminar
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
      OSLockMutex(&sCola);
      int delDecodificador = sPedirClave;
      int esperando = sEsperarClave;
      OSUnlockMutex(&sCola);
      // Mientras se espera un IDR (la cola se lleno o el decodificador fallo) la imagen esta detenida: se pide (PLI)
      // y, si no llega, se vuelve a pedir. (pc.c manda como mucho un PLI por segundo.)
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
   sUltimoEncolado = 0;
   sTiradosCola = sCongelados = sMsCongelado = 0;
   memset(sAlEncolar, 0, sizeof(sAlEncolar));
   sUltimaClave = 0;
   sMotivo[0] = 0;
   OSLockMutex(&sCola);
   sIni = sCuantos = sTomada = 0;
   sEsperarClave = 1; // hasta el primer IDR
   sPedirClave = 0;
   sDesbordes = 0;
   sNumPendientes = 0;
   OSUnlockMutex(&sCola);

   // Los canales que abre el cliente web (el servidor abre control_channel y remote_trace_channel). El de entrada
   // parcialmente confiable se anuncia como tal (300 ms, lo que pide NVIDIA si la oferta no dice otra cosa); lo que
   // se mande por el ira confiable (fase 3).
   const char *umbral = strstr(oferta, "a=ri.partialReliableThresholdMs:");
   uint32_t ms = umbral ? (uint32_t)strtoul(umbral + 32, NULL, 0) : 0;
   PcCanal canales[] = {{"input_channel_v1", "", 0, PC_CANAL_CONFIABLE, 0},
                        {"input_channel_partially_reliable", "", 2, PC_CANAL_PARCIAL_TIEMPO_D,
                         ms > 0 && ms <= 5000 ? ms : 300}};
   PcEventos ev = {.video = en_video, .mensaje = en_mensaje, .canales = en_canales};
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
