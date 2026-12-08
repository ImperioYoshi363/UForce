// rtc/plat.h para la Wii U: reloj del sistema, registro por UDP (WHBLog) y sockets de wut.
#include "plat_wiiu.h"
#include "rtc/plat.h"

#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <nn/nets2/somemopt.h>
#include <whb/log.h>

#include <arpa/inet.h>
#include <errno.h>
#include <malloc.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MEMORIA_RED (3 * 1024 * 1024) // lo maximo que acepta somemopt
// La pila de red usa este hilo hasta que se apaga (tambien al cerrar la app): con la pila de 4 MB que le da
// moonlight-wiiu. En GreenU 1.0 eran 16 KB, sospechosos de que la consola se quedara cargando al cerrar.
#define PILA_MEMORIA (4 * 1024 * 1024)

static volatile int sMemoriaRed; // 0 = sin pedir, 1 = pedida, -1 = fallo
static void *sBufRed;
static int sEsperaRed = 1;       // lo que devolvio SOMEMOPT_REQUEST_WAIT_FOR_INIT (1 = no se espero)

// ---------------------------------------------------------------- memoria de recepcion (somemopt)

static int hilo_memoria(int argc, void *argv)
{
   (void)argc;
   (void)argv;
   // No regresa hasta que la pila de red se apaga (al salir de la app). El bufer no se libera: es de la pila.
   if (somemopt(SOMEMOPT_REQUEST_INIT, sBufRed, MEMORIA_RED, SOMEMOPT_FLAGS_BIG_BUFFERS) < 0) {
      sMemoriaRed = -1;
      somemopt(SOMEMOPT_REQUEST_CANCEL_WAIT, NULL, 0, SOMEMOPT_FLAGS_NONE); // que el principal no se quede esperando
      return -1;
   }
   return 0;
}

void plat_wiiu_memoria_red(void)
{
   static OSThread hilo __attribute__((aligned(16)));
   if (sMemoriaRed) {
      return;
   }
   sMemoriaRed = 1;
   sBufRed = memalign(0x40, MEMORIA_RED);
   uint8_t *pila = memalign(16, PILA_MEMORIA);
   if (!sBufRed || !pila
       || !OSCreateThread(&hilo, hilo_memoria, 0, NULL, pila + PILA_MEMORIA, PILA_MEMORIA, 15,
                          OS_THREAD_ATTRIB_AFFINITY_ANY | OS_THREAD_ATTRIB_DETACHED)) {
      free(sBufRed);
      free(pila);
      sBufRed = NULL;
      sMemoriaRed = -1;
      return;
   }
   OSSetThreadName(&hilo, "UForce somemopt");
   OSResumeThread(&hilo);
   // Como moonlight-wiiu: ningun socket antes de que la pila de red tenga la memoria.
   if (sMemoriaRed == 1) {
      sEsperaRed = somemopt(SOMEMOPT_REQUEST_WAIT_FOR_INIT, NULL, 0, SOMEMOPT_FLAGS_NONE);
   }
}

const char *plat_wiiu_memoria_red_estado(void)
{
   static char s[64];
   snprintf(s, sizeof(s), "%s (espera %d)", sMemoriaRed == 1 ? "lista" : sMemoriaRed < 0 ? "fallo" : "sin pedir",
            sEsperaRed);
   return s;
}

int plat_wiiu_esperar_hilo(OSThread *hilo, uint32_t ms)
{
   for (uint32_t t = 0; !OSIsThreadTerminated(hilo); t += 10) {
      if (t >= ms) {
         return -1; // sigue corriendo: no se toca (ni su pila)
      }
      OSSleepTicks(OSMillisecondsToTicks(10));
   }
   int r = 0;
   OSJoinThread(hilo, &r);
   return 0;
}

// ---------------------------------------------------------------- reloj y registro

uint64_t plat_ms(void)
{
   return (uint64_t)OSTicksToMilliseconds(OSGetSystemTime());
}

uint64_t plat_us(void)
{
   return (uint64_t)OSTicksToMicroseconds(OSGetSystemTime());
}

void plat_log(const char *fmt, ...)
{
   char l[512];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(l, sizeof(l), fmt, ap);
   va_end(ap);
   WHBLogPrint(l);
}

// ---------------------------------------------------------------- UDP
//
// En la primera prueba de GreenU en la consola no llego ni un datagrama: ni la respuesta del STUN de Google ni las de ICE
// de xCloud (con la PC, en la misma red, el video de xCloud si llega). Por eso:
//  - recvfrom se intenta siempre, antes y despues de esperar; poll solo sirve para dormir mientras no hay nada;
//  - al abrir el socket hay una autoprueba (se manda un datagrama a si mismo) y, si no llega, se prueba la
//    siguiente configuracion del bufer de recepcion;
//  - pc.c pide la siguiente configuracion (plat_udp_otro_modo) si el STUN no contesta;
//  - plat_udp_diag escribe en el registro cuantos envios, esperas y lecturas hubo, con el ultimo errno.

enum { MODO_USRBUF, MODO_BUFER, MODO_SISTEMA, NUM_MODOS };
static const char *const NOMBRE_MODO[NUM_MODOS] = {"memoria de somemopt", "bufer normal", "valores del sistema"};
static int sModo;          // configuracion del socket abierto
static int sAutoprueba = 1; // 0 si la autoprueba no paso con ninguna configuracion (entonces no se repite)

static struct
{
   uint32_t env, envErr, rec, recErr, esp, espListo, espErr, pollNo;
   int errEnv, errRec, errEsp;
} sCont;

static void dormir_ms(int ms)
{
   OSSleepTicks(OSMillisecondsToTicks(ms));
}

// socket UDP en 0.0.0.0 con un puerto libre, sin bloqueo, con el bufer de recepcion de la configuracion 'modo'
static int abrir_modo(int modo, int *tam, int *usr)
{
   *tam = 0;
   *usr = 0;
   int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
   if (s < 0) {
      plat_log("udp: socket() fallo (errno %d)", errno);
      return -1;
   }
   struct sockaddr_in a;
   memset(&a, 0, sizeof(a));
   a.sin_family = AF_INET;
   a.sin_addr.s_addr = htonl(INADDR_ANY);
   if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
      plat_log("udp: bind fallo (errno %d)", errno);
      close(s);
      return -1;
   }
   if (plat_udp_puerto(s) == 0) {
      // por si la pila no reparte un puerto al pedir el 0: uno al azar de los dinamicos
      close(s);
      s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
      if (s < 0) {
         return -1;
      }
      int ok = 0;
      for (int i = 0; i < 8 && !ok; i++) {
         a.sin_port = htons((uint16_t)(49152 + (uint32_t)(OSGetTick() + i * 977) % 16000));
         ok = bind(s, (struct sockaddr *)&a, sizeof(a)) == 0;
      }
      plat_log("udp: getsockname dio el puerto 0; puerto fijo %s", ok ? "elegido" : "IMPOSIBLE");
      if (!ok) {
         close(s);
         return -1;
      }
   }
   int uno = 1;
   if (setsockopt(s, SOL_SOCKET, SO_NONBLOCK, &uno, sizeof(uno)) != 0) {
      plat_log("udp: SO_NONBLOCK fallo (errno %d)", errno);
   }
   static const int tamanos[] = {1024 * 1024, 512 * 1024, 256 * 1024, 128 * 1024, 64 * 1024};
   const unsigned n = sizeof(tamanos) / sizeof(tamanos[0]);
   unsigned desde = n; // MODO_SISTEMA: no se toca
   if (modo == MODO_USRBUF) {
      *usr = sMemoriaRed > 0 && setsockopt(s, SOL_SOCKET, SO_RUSRBUF, &uno, sizeof(uno)) == 0;
      desde = *usr ? 0 : 2;
   } else if (modo == MODO_BUFER) {
      desde = 2; // 256 KB o menos sin la memoria de somemopt
   }
   for (unsigned i = desde; i < n; i++) {
      if (setsockopt(s, SOL_SOCKET, SO_RCVBUF, &tamanos[i], sizeof(tamanos[i])) == 0) {
         break;
      }
   }
   socklen_t l = sizeof(*tam);
   if (getsockopt(s, SOL_SOCKET, SO_RCVBUF, tam, &l) != 0) {
      *tam = -1;
   }
   return s;
}

// Lee un datagrama si hay uno pendiente (sin esperar): bytes, o 0.
//
// recvfrom siempre va a un bufer alineado a 2048 (lineas de cache completas, sin cruzar pagina) y de ahi se copia.
// En la consola, recvfrom con el bufer de 2048 bytes de Pc fallo con EMSGSIZE (SO_EMSGSIZE de nsysnet) en cada
// llamada mientras poll avisaba datos: el datagrama se quedaba atorado y no llego nada en toda la partida. La
// autoprueba (bufer de 64 bytes) si leia, y en otra partida el mismo bufer de Pc funciono: depende de donde caiga
// Pc en la memoria, o sea de la alineacion.
#define LECTURA 2048 // los paquetes de WebRTC caben en 1500; alineado a su tamano nunca cruza una pagina de 4 KB
static int leer(int s, PlatDir *de, void *b, int max)
{
   uint8_t crudo[2 * LECTURA];
   uint8_t *alineado = (uint8_t *)(((uintptr_t)crudo + LECTURA - 1) & ~(uintptr_t)(LECTURA - 1));
   struct sockaddr_in a;
   socklen_t l = sizeof(a);
   int r = recvfrom(s, alineado, LECTURA, 0, (struct sockaddr *)&a, &l);
   if (r < 0) {
      int e = errno;
      if (e != EWOULDBLOCK && e != EAGAIN) {
         sCont.recErr++;
         sCont.errRec = e;
      }
      if (e == EMSGSIZE) {
         // un datagrama de verdad mas grande que LECTURA: se saca con un bufer de 64 KB para que no tape la cola
         static uint8_t grande[65536] __attribute__((aligned(64)));
         l = sizeof(a);
         int t = recvfrom(s, grande, sizeof(grande), 0, (struct sockaddr *)&a, &l);
         if (sCont.recErr <= 3) {
            plat_log("udp: recvfrom dio EMSGSIZE; con 64 KB: %d bytes (errno %d)", t, t < 0 ? errno : 0);
         }
      }
      return 0;
   }
   sCont.rec++;
   if (r > max) {
      r = max; // no pasa con WebRTC (los paquetes caben en 1500 bytes)
   }
   memcpy(b, alineado, (size_t)r);
   de->ip = ntohl(a.sin_addr.s_addr);
   de->puerto = ntohs(a.sin_port);
   return r;
}

// La autoprueba: un datagrama a si mismo por 127.0.0.1 y por la IP de la red local. Devuelve cuantos llegaron
// (y cuantos se mandaron en *mandados); *pollVio dice si poll aviso que habia datos.
static int autoprueba(int s, int *mandados, int *pollVio)
{
   static const char marca[] = "UForce autoprueba";
   PlatDir d = {0x7F000001, (uint16_t)plat_udp_puerto(s)};
   *mandados = 0;
   *pollVio = 0;
   *mandados += plat_udp_enviar(s, &d, marca, sizeof(marca)) > 0;
   uint32_t ip;
   if (plat_ip_local(&ip) == 0) {
      d.ip = ip;
      *mandados += plat_udp_enviar(s, &d, marca, sizeof(marca)) > 0;
   }
   if (!*mandados) {
      return 0;
   }
   *pollVio = plat_udp_esperar(s, 300);
   int llegaron = 0;
   uint64_t fin = plat_ms() + 300;
   char b[64];
   while (llegaron < *mandados && plat_ms() < fin) {
      PlatDir de;
      int r = leer(s, &de, b, sizeof(b));
      if (r == (int)sizeof(marca) && !memcmp(b, marca, sizeof(marca))) {
         llegaron++;
      } else if (r <= 0) {
         dormir_ms(5);
      }
   }
   PlatDir de;
   while (leer(s, &de, b, sizeof(b)) > 0) {
   }
   return llegaron;
}

// abre con la configuracion 'modo' y hace la autoprueba (si sirve): socket, o -1; *paso = 1 si la paso
static int abrir_y_probar(int modo, int *paso)
{
   int tam, usr;
   *paso = 0;
   int s = abrir_modo(modo, &tam, &usr);
   if (s < 0) {
      return -1;
   }
   char prueba[96] = "sin autoprueba";
   if (sAutoprueba) {
      int mandados, pollVio;
      int llegaron = autoprueba(s, &mandados, &pollVio);
      *paso = llegaron > 0;
      snprintf(prueba, sizeof(prueba), "autoprueba: llegaron %d de %d, poll %s", llegaron, mandados,
               pollVio ? "aviso" : "NO aviso");
   }
   plat_log("udp: socket %d en el puerto %d, %s%s (bufer de recepcion %d KB), %s", s, plat_udp_puerto(s),
            NOMBRE_MODO[modo], modo == MODO_USRBUF && !usr ? " NO disponible" : "", tam / 1024, prueba);
   memset(&sCont, 0, sizeof(sCont)); // plat_udp_diag cuenta solo el trafico de verdad de este socket
   return s;
}

int plat_udp_abrir(void)
{
   for (int modo = 0; modo < NUM_MODOS && sAutoprueba; modo++) {
      int paso;
      int s = abrir_y_probar(modo, &paso);
      if (s >= 0 && paso) {
         sModo = modo;
         return s;
      }
      if (s >= 0) {
         close(s);
      }
   }
   // Ninguna paso (o ya se sabe que no pasa: puede que la consola no se entregue datagramas a si misma).
   // Se usa la primera configuracion; si el STUN no contesta, pc.c pedira las otras.
   if (sAutoprueba) {
      plat_log("udp: la autoprueba no paso con ninguna configuracion");
      sAutoprueba = 0;
   }
   int paso;
   sModo = 0;
   return abrir_y_probar(sModo, &paso);
}

int plat_udp_otro_modo(int s)
{
   for (int modo = sModo + 1; modo < NUM_MODOS; modo++) {
      int paso;
      int nuevo = abrir_y_probar(modo, &paso);
      if (nuevo >= 0) {
         close(s);
         sModo = modo;
         return nuevo;
      }
   }
   return -1;
}

void plat_udp_diag(const char *cuando)
{
   plat_log("udp (%s): %s; envios %u (fallaron %u, errno %d); lecturas %u (errores %u, errno %d); esperas %u "
            "(con datos %u, fallaron %u, errno %d; %u veces poll dijo que no y si habia)",
            cuando, NOMBRE_MODO[sModo], sCont.env, sCont.envErr, sCont.errEnv, sCont.rec, sCont.recErr, sCont.errRec,
            sCont.esp, sCont.espListo, sCont.espErr, sCont.errEsp, sCont.pollNo);
}

int plat_udp_puerto(int s)
{
   struct sockaddr_in a;
   socklen_t l = sizeof(a);
   if (getsockname(s, (struct sockaddr *)&a, &l) != 0) {
      return 0;
   }
   return ntohs(a.sin_port);
}

int plat_udp_enviar(int s, const PlatDir *d, const void *b, int n)
{
   struct sockaddr_in a;
   memset(&a, 0, sizeof(a));
   a.sin_family = AF_INET;
   a.sin_addr.s_addr = htonl(d->ip);
   a.sin_port = htons(d->puerto);
   int r = sendto(s, b, (size_t)n, 0, (struct sockaddr *)&a, sizeof(a));
   if (r < 0) {
      sCont.envErr++;
      sCont.errEnv = errno;
      if (sCont.envErr <= 3) {
         plat_log("udp: sendto fallo (errno %d)", errno);
      }
      return -1;
   }
   sCont.env++;
   return r;
}

int plat_udp_esperar(int s, int esperaMs)
{
   struct pollfd p;
   p.fd = s;
   p.events = POLLIN;
   p.revents = 0;
   sCont.esp++;
   int r = poll(&p, 1, esperaMs);
   if (r < 0) {
      sCont.espErr++;
      sCont.errEsp = errno;
      return 0;
   }
   if (r > 0 && (p.revents & POLLIN)) {
      sCont.espListo++;
      return 1;
   }
   return 0;
}

int plat_udp_recibir(int s, PlatDir *de, void *b, int max, int esperaMs)
{
   int r = leer(s, de, b, max);
   if (r > 0 || esperaMs <= 0) {
      return r;
   }
   uint64_t t0 = plat_ms();
   int aviso = plat_udp_esperar(s, esperaMs);
   r = leer(s, de, b, max);
   if (r > 0) {
      sCont.pollNo += !aviso;
      return r;
   }
   if (!aviso) {
      // si poll regreso antes de tiempo (o con error), se duerme lo que falta: el hilo no debe girar en vacio
      int pasado = (int)(plat_ms() - t0);
      if (pasado < esperaMs) {
         dormir_ms(esperaMs - pasado);
         r = leer(s, de, b, max);
         sCont.pollNo += r > 0;
      }
   }
   return r;
}

void plat_udp_cerrar(int s)
{
   close(s);
}

int plat_ip_local(uint32_t *ip)
{
   // conectar un socket UDP no manda nada, pero hace que el sistema elija la interfaz de salida
   int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
   if (s < 0) {
      return -1;
   }
   struct sockaddr_in a;
   memset(&a, 0, sizeof(a));
   a.sin_family = AF_INET;
   a.sin_addr.s_addr = htonl(0x08080808);
   a.sin_port = htons(53);
   int r = -1;
   if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
      socklen_t l = sizeof(a);
      if (getsockname(s, (struct sockaddr *)&a, &l) == 0 && a.sin_addr.s_addr != 0) {
         *ip = ntohl(a.sin_addr.s_addr);
         r = 0;
      }
   }
   close(s);
   return r;
}

int plat_resolver(const char *host, uint32_t *ip)
{
   struct addrinfo pista, *res = NULL;
   memset(&pista, 0, sizeof(pista));
   pista.ai_family = AF_INET;
   pista.ai_socktype = SOCK_DGRAM;
   if (getaddrinfo(host, NULL, &pista, &res) != 0 || !res) {
      return -1;
   }
   *ip = ntohl(((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr);
   freeaddrinfo(res);
   return 0;
}
