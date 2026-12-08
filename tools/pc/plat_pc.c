// rtc/plat.h para Windows (Winsock), para probar en la PC la conexion de UForce (copiado de tools/rtc_pc de GreenU).
#include "plat.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int sListo;

static void iniciar(void)
{
   if (!sListo) {
      WSADATA w;
      WSAStartup(MAKEWORD(2, 2), &w);
      sListo = 1;
   }
}

uint64_t plat_ms(void)
{
   static LARGE_INTEGER f;
   LARGE_INTEGER c;
   if (!f.QuadPart) {
      QueryPerformanceFrequency(&f);
   }
   QueryPerformanceCounter(&c);
   return (uint64_t)(c.QuadPart * 1000 / f.QuadPart);
}

uint64_t plat_us(void)
{
   static LARGE_INTEGER f;
   LARGE_INTEGER c;
   if (!f.QuadPart) {
      QueryPerformanceFrequency(&f);
   }
   QueryPerformanceCounter(&c);
   return (uint64_t)(c.QuadPart / f.QuadPart * 1000000 + c.QuadPart % f.QuadPart * 1000000 / f.QuadPart);
}

void plat_log(const char *fmt, ...)
{
   static uint64_t t0;
   if (!t0) {
      t0 = plat_ms();
   }
   va_list ap;
   va_start(ap, fmt);
   fprintf(stderr, "[%7.3f] ", (plat_ms() - t0) / 1000.0);
   vfprintf(stderr, fmt, ap);
   fputc('\n', stderr);
   fflush(stderr);
   va_end(ap);
}

int plat_udp_abrir(void)
{
   iniciar();
   SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
   if (s == INVALID_SOCKET) {
      return -1;
   }
   struct sockaddr_in a = {0};
   a.sin_family = AF_INET;
   a.sin_addr.s_addr = htonl(INADDR_ANY);
   if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
      closesocket(s);
      return -1;
   }
   int tam = 4 * 1024 * 1024;
   setsockopt(s, SOL_SOCKET, SO_RCVBUF, (const char *)&tam, sizeof(tam));
   u_long nb = 1;
   ioctlsocket(s, FIONBIO, &nb);
   // sin esto, un ICMP "puerto inalcanzable" hace fallar el siguiente recvfrom con WSAECONNRESET
   DWORD no = FALSE;
   DWORD dev = 0;
   WSAIoctl(s, _WSAIOW(IOC_VENDOR, 12), &no, sizeof(no), NULL, 0, &dev, NULL, NULL);
   return (int)s;
}

int plat_udp_puerto(int s)
{
   struct sockaddr_in a;
   int l = sizeof(a);
   if (getsockname((SOCKET)s, (struct sockaddr *)&a, &l) != 0) {
      return 0;
   }
   return ntohs(a.sin_port);
}

int plat_udp_enviar(int s, const PlatDir *d, const void *b, int n)
{
   struct sockaddr_in a = {0};
   a.sin_family = AF_INET;
   a.sin_addr.s_addr = htonl(d->ip);
   a.sin_port = htons(d->puerto);
   int r = sendto((SOCKET)s, (const char *)b, n, 0, (struct sockaddr *)&a, sizeof(a));
   return r == SOCKET_ERROR ? -1 : r;
}

int plat_udp_esperar(int s, int esperaMs)
{
   fd_set f;
   FD_ZERO(&f);
   FD_SET((SOCKET)s, &f);
   struct timeval t = {esperaMs / 1000, (esperaMs % 1000) * 1000};
   return select(0, &f, NULL, NULL, &t) > 0;
}

// Para probar (stream_prueba.exe): a partir de los 5 s, la "red" se detiene plat_prueba_pausa_ms de cada
// plat_prueba_cada_ms. No se lee el socket: lo que llega se junta en su bufer y luego entra todo de golpe, como el
// Wi-Fi de la consola cuando se atora.
int plat_prueba_pausa_ms, plat_prueba_cada_ms;

static int en_pausa(void)
{
   static uint64_t t0;
   if (plat_prueba_pausa_ms <= 0 || plat_prueba_cada_ms <= plat_prueba_pausa_ms) {
      return 0;
   }
   uint64_t a = plat_ms();
   if (!t0) {
      t0 = a;
   }
   if (a - t0 < 5000) {
      return 0;
   }
   uint64_t f = (a - t0 - 5000) % (uint64_t)plat_prueba_cada_ms;
   return f >= (uint64_t)(plat_prueba_cada_ms - plat_prueba_pausa_ms);
}

int plat_udp_recibir(int s, PlatDir *de, void *b, int max, int esperaMs)
{
   if (en_pausa()) {
      if (esperaMs > 0) {
         Sleep((DWORD)esperaMs);
      }
      return 0;
   }
   if (esperaMs > 0 && !plat_udp_esperar(s, esperaMs)) {
      return 0;
   }
   struct sockaddr_in a;
   int l = sizeof(a);
   int r = recvfrom((SOCKET)s, (char *)b, max, 0, (struct sockaddr *)&a, &l);
   if (r == SOCKET_ERROR) {
      int e = WSAGetLastError();
      return (e == WSAEWOULDBLOCK || e == WSAECONNRESET || e == WSAEMSGSIZE) ? 0 : -1;
   }
   de->ip = ntohl(a.sin_addr.s_addr);
   de->puerto = ntohs(a.sin_port);
   return r;
}

void plat_udp_cerrar(int s)
{
   closesocket((SOCKET)s);
}

int plat_ip_local(uint32_t *ip)
{
   iniciar();
   // conectar un socket UDP no manda nada, pero hace que el sistema elija la interfaz de salida
   SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
   if (s == INVALID_SOCKET) {
      return -1;
   }
   struct sockaddr_in a = {0};
   a.sin_family = AF_INET;
   a.sin_addr.s_addr = htonl(0x08080808);
   a.sin_port = htons(53);
   int r = -1;
   if (connect(s, (struct sockaddr *)&a, sizeof(a)) == 0) {
      int l = sizeof(a);
      if (getsockname(s, (struct sockaddr *)&a, &l) == 0) {
         *ip = ntohl(a.sin_addr.s_addr);
         r = 0;
      }
   }
   closesocket(s);
   return r;
}

int plat_resolver(const char *host, uint32_t *ip)
{
   iniciar();
   // UFORCE_SOLO_LOCAL=1 (tools/pc/probar_fase2.py): nada de nombres de afuera, asi la prueba no le pregunta su IP
   // publica al STUN de Google (stun.l.google.com) y no sale de la PC
   unsigned a, b, c, d;
   char resto;
   if (getenv("UFORCE_SOLO_LOCAL") && strcmp(host, "localhost") != 0
       && sscanf(host, "%u.%u.%u.%u%c", &a, &b, &c, &d, &resto) != 4) {
      plat_log("plat_pc: UFORCE_SOLO_LOCAL: no resuelvo %s", host);
      return -1;
   }
   struct addrinfo pista = {0}, *res = NULL;
   pista.ai_family = AF_INET;
   pista.ai_socktype = SOCK_DGRAM;
   if (getaddrinfo(host, NULL, &pista, &res) != 0 || !res) {
      return -1;
   }
   *ip = ntohl(((struct sockaddr_in *)res->ai_addr)->sin_addr.s_addr);
   freeaddrinfo(res);
   return 0;
}

int plat_udp_otro_modo(int s)
{
   (void)s;
   return -1; // en la PC hay una sola configuracion
}

void plat_udp_diag(const char *cuando)
{
   plat_log("udp (%s): sin contadores en la PC", cuando);
}

// Lo de plat_wiiu.h que usan los modulos de la consola.
#include "plat_wiiu.h"

int plat_wiiu_esperar_hilo(OSThread *hilo, uint32_t ms)
{
   for (uint32_t t = 0; !OSIsThreadTerminated(hilo); t += 10) {
      if (t >= ms) {
         return -1;
      }
      Sleep(10);
   }
   int r = 0;
   OSJoinThread(hilo, &r);
   return 0;
}

void plat_wiiu_memoria_red(void)
{
}

const char *plat_wiiu_memoria_red_estado(void)
{
   return "PC";
}
