// UForce: GeForce NOW en la Wii U. Inicio de sesion con codigo (y QR) en la pagina de NVIDIA, la biblioteca de la
// cuenta con sus caratulas, buscador con teclado en pantalla y opciones (idioma, actualizar, cerrar sesion). Jugar:
// la sesion, la fila, el video H.264 en la TV y el GamePad y, desde la fase 3, el sonido, los controles (el GamePad y
// los controles Pro como un mando de Xbox), la vibracion, el raton (la pantalla tactil) y un teclado en pantalla
// (teclado_juego.c) para escribir en el juego o iniciar sesion en las tiendas.
//
// Pantallas en TV y GamePad; el registro va por UDP (tools/udp_log.py de GreenU en la PC). En SD:/wiiu/uforce/ se
// guardan la sesion (cuenta.json), los ajustes (ajustes.txt), las caratulas (caratulas/) y los pasos del ultimo
// cierre de la app (salida.txt). Basado en la pantalla de GreenU.
#include "ajustes.h"
#include "caratulas.h"
#include "decodificador.h"
#include "gfn.h"
#include "gpu.h"
#include "idioma.h"
#include "plat_wiiu.h"
#include "qrcodegen.h"
#include "red.h"
#include "sps.h"
#include "encuadre.h"
#include "stream.h"
#include "teclado_juego.h"
#include "texto.h"

#include <coreinit/thread.h>
#include <coreinit/time.h>
#include <coreinit/userconfig.h>
#include <padscore/kpad.h>
#include <padscore/wpad.h>
#include <proc_ui/procui.h>
#include <sndcore2/core.h>
#include <vpad/input.h>
#include <whb/log.h>
#include <whb/log_udp.h>
#include <whb/proc.h>

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define VERSION "0.4"
#define CARPETA_APP "fs:/vol/external01/wiiu/uforce"
#define ARCHIVO_SALIDA CARPETA_APP "/salida.txt"

#define FONDO    0x0F1218
#define PANEL    0x1A1F29
#define PANEL2   0x272E3C
#define ACENTO   0x4DA3FF
#define BLANCO   0xF2F5F7
#define CLARO    0xC8D0D4
#define GRIS     0x95A3AB
#define ROJO     0xFF7A70
#define AMARILLO 0xFFD166

// Cuadricula de caratulas: 7 x 2 de 140x210 (como la caja de un juego), con el nombre abajo.
#define COLUMNAS  7
#define FILAS     2
#define CAR_W     140.0f
#define CAR_H     210.0f
#define PASO_X    164.0f
#define PASO_Y    250.0f
#define REJILLA_X 78.0f // (1280 - (7 x 140 + 6 x 24)) / 2
#define REJILLA_Y 150.0f

// Teclado en pantalla: 10 columnas de teclas de 76x50.
#define TECLA_W    76.0f
#define TECLA_H    50.0f
#define TECLA_AIRE 8.0f
#define TECLADO_X  224.0f // (1280 - (10 x 76 + 9 x 8)) / 2
#define TECLADO_Y  372.0f

#define SALIR_MS 1500 // mantener - y + para dejar de jugar
#define SIN_VIDEO_AVISO_MS 3000 // la imagen detenida tanto: se avisa que la conexion se corto

enum
{
   OPC_IDIOMA,
   OPC_ACTUALIZAR,
   OPC_CERRAR,
   NUM_OPCIONES
};
#define OPC_Y    246.0f // primera fila del panel de opciones
#define OPC_PASO 64.0f
#define OPC_ALTO 56.0f

// Ficha del juego (A en la lista): caratula grande y las tiendas desde las que se puede jugar.
#define FICHA_X     190.0f
#define FICHA_Y     130.0f
#define FICHA_W     900.0f
#define FICHA_H     480.0f
#define FICHA_TEXTO 450.0f // donde empieza la columna de texto
#define TIENDA_ALTO 44.0f

typedef struct
{
   // lista
   int sel;                          // posicion en vis[] (lo que se ve con la busqueda)
   int fila;                         // primera fila visible de la cuadricula
   int vis[GFN_MAX_JUEGOS];          // indices de sInfo.juegos que coinciden con la busqueda
   int numVis;
   char busqueda[48];                // lo escrito (UTF-8)
   char normas[GFN_MAX_JUEGOS][96];  // nombres para buscar (minusculas, sin acentos ni signos)
   char cortos[GFN_MAX_JUEGOS][64];  // nombres recortados al ancho de la caratula ("" = falta calcular)
   // teclado
   int teclado;
   int tcol, tfila;
   // ficha del juego
   int ficha;
   int fichaVar;         // tienda elegida en la ficha
   float fichaTiendasY;  // donde empezaron las filas de tiendas en el ultimo dibujo (para tocar)
   // opciones
   int opciones;
   int opcion;
   uint64_t cerrarHasta; // dos veces para cerrar sesion
   // general
   char aviso[200];
   uint64_t avisoHasta;
   uint32_t cuadro;
   int tocando;
   // partida
   uint64_t jugandoDesde;
   uint64_t salirDesde; // desde cuando se mantienen - y + (0 = no)
   int verEstad;        // el boton Numeros del GamePad: numeros de la conexion encima del video
   uint64_t finServidorMs; // cuando se acaba la sesion segun el ultimo aviso de GeForce NOW (0 = no hubo)
   int avisosTiempo;       // avisos propios ya mostrados: 1 = el de 5 minutos, 2 = el del ultimo minuto
} Ui;

typedef struct
{
   int ok;                  // el decodificador abrio en la prueba al empezar la app
   int reiniciar;           // empezo una partida: abrir el decodificador en cuanto la app este al frente
   const FrameNV12 *cuadro; // ultimo cuadro decodificado (NULL = todavia ninguno)
   double ts;
   uint32_t decodificados, errores;
   int32_t ultimoError;
   uint64_t ticks, ticksMax; // tiempo de decodificacion en la ventana de 1 s
   uint32_t ventanaCuadros;
   uint64_t ventanaDesde;
   uint64_t bytesAntes;      // bytes de video que habian llegado al empezar la ventana
   float fps, msDecodificar, msMax, mbps;
   SpsInfo sps;              // el SPS del ultimo IDR (sps.largo = 0: todavia ninguno)
   uint32_t reinicios;       // veces que se reinicio el decodificador en esta partida
} Video;

static GfnInfo sInfo;
static Ui sUi;
static Video sVideo;
static int sDrc; // la pantalla que se esta dibujando (1 = GamePad)

static void botones_tactiles(void);

static void avisar(const char *msg, uint32_t ms)
{
   snprintf(sUi.aviso, sizeof(sUi.aviso), "%s", msg);
   sUi.avisoHasta = gfn_ahora_ms() + ms;
}

// ---------------------------------------------------------------- el tiempo de la sesion

// Lo que le queda a la sesion en ms: lo que dijo GeForce NOW la ultima vez (SESSION_LENGTH_TIMER o timerNotification)
// o, si no dijo, lo que dura la de la cuenta gratis desde que se dio el servidor. -1 si no se sabe.
static int64_t tiempo_restante(uint64_t ahora)
{
   if (sUi.finServidorMs) {
      return (int64_t)sUi.finServidorMs - (int64_t)ahora;
   }
   if (sInfo.limiteS > 0 && sInfo.sesionDesdeMs) {
      return (int64_t)sInfo.sesionDesdeMs + (int64_t)sInfo.limiteS * 1000 - (int64_t)ahora;
   }
   return -1;
}

static void texto_quedan(char *l, size_t n, int64_t ms)
{
   if (ms < 0) {
      snprintf(l, n, "%s", T("La sesión de GeForce NOW está por terminar"));
   } else if (ms >= 120000) {
      snprintf(l, n, T("Quedan %d minutos de sesión"), (int)((ms + 59999) / 60000));
   } else {
      snprintf(l, n, T("Quedan %d segundos de sesión"), (int)((ms + 999) / 1000));
   }
}

// Los avisos del tiempo: los de GeForce NOW (timerNotification) en cuanto llegan y, si se sabe cuanto queda, uno a
// los 5 minutos y otro en el ultimo minuto (los que GeForce NOW ya dio no se repiten).
static void avisos_tiempo(uint64_t ahora)
{
   int codigo, seg;
   char l[160];
   uint32_t falta;
   if (stream_tomar_falta(&falta)) {
      // SESSION_LENGTH_TIMER (consola, 10 dic 2026: beforeEventMS 3599892 a los 7 s de darse el servidor). Manda
      // sobre la cuenta propia y sirve tambien sin anuncios (cuentas de pago); no se muestra aviso.
      sUi.finServidorMs = ahora + falta;
      WHBLogPrintf("ui: GeForce NOW dice que a la sesion le quedan %u s", (unsigned)(falta / 1000));
   }
   if (stream_tomar_aviso_tiempo(&codigo, &seg)) {
      if (codigo == 4) {
         snprintf(l, sizeof(l), "%s", T("GeForce NOW no ve actividad: mueve el control para no perder la sesión"));
      } else {
         if (seg >= 0) {
            sUi.finServidorMs = ahora + (uint64_t)seg * 1000;
            sUi.avisosTiempo |= seg <= 330 ? 1 : 0;
            sUi.avisosTiempo |= seg <= 90 ? 3 : 0;
         }
         texto_quedan(l, sizeof(l), seg >= 0 ? (int64_t)seg * 1000 : -1);
      }
      WHBLogPrintf("ui: aviso del tiempo (de GeForce NOW): %s", l);
      avisar(l, 10000);
      return;
   }
   int64_t q = tiempo_restante(ahora);
   if (q <= 0) {
      return;
   }
   if (q <= 60000 && !(sUi.avisosTiempo & 2)) {
      sUi.avisosTiempo |= 3;
      texto_quedan(l, sizeof(l), q);
      WHBLogPrintf("ui: aviso del tiempo: %s", l);
      avisar(l, 10000);
   } else if (q <= 5 * 60000 && !(sUi.avisosTiempo & 1)) {
      sUi.avisosTiempo |= 1;
      texto_quedan(l, sizeof(l), q);
      WHBLogPrintf("ui: aviso del tiempo: %s", l);
      avisar(l, 10000);
   }
}

// ---------------------------------------------------------------- video

// Decodifica lo que haya llegado y se muestra el ultimo. Normalmente es un cuadro por vuelta (8.2 ms de los 16.7
// del vsync). Si el Wi-Fi se atoro y luego llego todo de golpe, se decodifican seguidos sin mostrarlos, hasta
// DECODIFICAR_MAX_MS por vuelta, para alcanzar al presente (stream.c guarda hasta 24 cuadros).
#define DECODIFICAR_MAX_MS 100

static void sps_texto(const SpsInfo *s, char *t, int n)
{
   snprintf(t, (size_t)n, "%dx%d, perfil %d, nivel %d.%d, %d cuadros de referencia", s->ancho, s->alto, s->perfil,
            s->nivel / 10, s->nivel % 10, s->refs);
}

// Cierra y vuelve a abrir el decodificador, dejando en pantalla el ultimo cuadro. 0 si funciono.
static int reiniciar_decodificador(void)
{
   char info[96];
   sVideo.reinicios++;
   if (dec_reiniciar(info, sizeof(info)) != 0) {
      WHBLogPrintf("video: no se pudo reiniciar el decodificador: %s", info);
      sVideo.cuadro = NULL; // la memoria de los cuadros ya no existe
      avisar(T("El decodificador de video de la consola no abrió (ver el registro)"), 4000);
      return -1;
   }
   return 0;
}

// En cada IDR: si el SPS cambio (el servidor cambia el tamano del video cuando la red va mal, por ejemplo), el
// decodificador de la Wii U no sigue con el nuevo sin reiniciarse: falla con todos los cuadros, claves incluidos.
static void revisar_sps(const StCuadro *c)
{
   SpsInfo n;
   int r = sps_buscar(c->datos, (uint32_t)c->largo, &n);
   if (r == 0) {
      return;
   }
   char t[2][120];
   sps_texto(&n, t[1], sizeof(t[1]));
   if (r < 0) {
      WHBLogPrintf("video: SPS que no se pudo leer (%d bytes)", n.largo);
   } else if (!sVideo.sps.largo) {
      WHBLogPrintf("video: SPS %s", t[1]);
   } else if (sps_distinto(&n, &sVideo.sps)) {
      sps_texto(&sVideo.sps, t[0], sizeof(t[0]));
      WHBLogPrintf("video: el SPS cambio (%s -> %s): se reinicia el decodificador", t[0], t[1]);
      reiniciar_decodificador();
   }
   sVideo.sps = n;
}

static void decodificar(void)
{
   StCuadro c;
   if (!dec_abierto()) {
      while (stream_tomar_cuadro(&c)) {
         stream_soltar_cuadro();
      }
      return;
   }
   OSTime desde = OSGetTime();
   while (OSGetTime() - desde < (OSTime)OSMillisecondsToTicks(DECODIFICAR_MAX_MS) && stream_tomar_cuadro(&c)) {
      uint64_t t = 0;
      if (c.clave) {
         revisar_sps(&c);
         if (!dec_abierto()) {
            stream_soltar_cuadro();
            break;
         }
      }
      int32_t r = dec_decode(c.datos, (uint32_t)c.largo, sVideo.ts, &t);
      if ((r & ~0xFF) != 0 && c.clave) {
         // un IDR que falla con el mismo SPS: el decodificador se trabo; reiniciado, el mismo IDR se vuelve a intentar
         // (todos los IDR de GeForce NOW traen su SPS y PPS). En el registro, los 10 primeros y luego 1 de cada 30.
         int contar = sVideo.reinicios < 10 || sVideo.reinicios % 30 == 0;
         if (contar) {
            WHBLogPrintf("video: el decodificador fallo con 0x%X en un IDR (%u bytes): se reinicia (%u) y se reintenta",
                         (unsigned)r, (unsigned)c.largo, (unsigned)sVideo.reinicios + 1);
         }
         if (reiniciar_decodificador() != 0) {
            stream_soltar_cuadro();
            break;
         }
         uint64_t t2 = 0;
         r = dec_decode(c.datos, (uint32_t)c.largo, sVideo.ts, &t2);
         t += t2;
         if (contar) {
            WHBLogPrintf("video: el IDR despues de reiniciar: %s (0x%X)", (r & ~0xFF) ? "fallo otra vez" : "bien",
                         (unsigned)r);
         }
      }
      stream_soltar_cuadro();
      sVideo.ts += 1.0 / 60.0;
      sVideo.decodificados++;
      sVideo.ventanaCuadros++;
      sVideo.ticks += t;
      if (t > sVideo.ticksMax) {
         sVideo.ticksMax = t;
      }
      if ((r & ~0xFF) != 0) {
         sVideo.errores++;
         if (sVideo.errores <= 10 || r != sVideo.ultimoError) {
            WHBLogPrintf("video: el decodificador fallo con 0x%X (%u bytes, %s)", (unsigned)r, (unsigned)c.largo,
                         c.clave ? "IDR" : "no IDR");
         }
         sVideo.ultimoError = r;
         stream_pedir_clave();
         break;
      }
   }
   const FrameNV12 *f = dec_frame();
   if (f) {
      if (!sVideo.cuadro) {
         WHBLogPrintf("video: primer cuadro decodificado: %dx%d (pitch %d)", (int)f->width, (int)f->height,
                      (int)f->pitch);
      }
      sVideo.cuadro = f;
   }
   uint64_t ahora = gfn_ahora_ms();
   if (ahora - sVideo.ventanaDesde >= 1000) {
      float seg = (float)(ahora - sVideo.ventanaDesde) / 1000.0f;
      PcEstad s;
      uint32_t cola, desbordes;
      stream_estad(&s, &cola, &desbordes);
      if (s.bytesVideo >= sVideo.bytesAntes) {
         sVideo.mbps = (float)(s.bytesVideo - sVideo.bytesAntes) * 8.0f / 1000000.0f / seg;
      }
      sVideo.bytesAntes = s.bytesVideo;
      sVideo.fps = (float)sVideo.ventanaCuadros / seg;
      sVideo.msDecodificar =
         sVideo.ventanaCuadros ? (float)OSTicksToMicroseconds(sVideo.ticks) / 1000.0f / (float)sVideo.ventanaCuadros
                               : 0.0f;
      sVideo.msMax = (float)OSTicksToMicroseconds(sVideo.ticksMax) / 1000.0f;
      sVideo.ventanaCuadros = 0;
      sVideo.ticks = sVideo.ticksMax = 0;
      sVideo.ventanaDesde = ahora;
   }
}

// El decodificador solo esta abierto durante la partida: se abre al empezar cada una (nada de la anterior) y se
// cierra al terminar. Las dos cosas solo con la app al frente (en segundo plano dec_close no responde).
static void video_cerrar(void)
{
   if (dec_abierto()) {
      dec_close();
      WHBLogPrintf("video: decodificador cerrado (%u reinicios, %u errores)", (unsigned)sVideo.reinicios,
                   (unsigned)sVideo.errores);
   }
   sVideo.cuadro = NULL;
}

static void video_reiniciar(void)
{
   video_cerrar();
   if (sVideo.ok) {
      char info[160];
      if (dec_open(info, sizeof(info)) != 0) {
         WHBLogPrintf("video: %s", info);
         avisar(T("El decodificador de video de la consola no abrió (ver el registro)"), 4000);
      }
   }
   sVideo.cuadro = NULL;
   sVideo.ts = 0.0;
   sVideo.decodificados = sVideo.errores = sVideo.reinicios = 0;
   memset(&sVideo.sps, 0, sizeof(sVideo.sps));
   sVideo.ventanaCuadros = 0;
   sVideo.ventanaDesde = gfn_ahora_ms();
   sVideo.bytesAntes = 0;
   sVideo.fps = sVideo.msDecodificar = sVideo.msMax = sVideo.mbps = 0.0f;
}

// ---------------------------------------------------------------- QR del inicio de sesion

// La pagina de NVIDIA con el codigo ya puesto (verification_uri_complete): escanearlo con el celular evita
// escribir la direccion y el codigo. Si NVIDIA no la manda, el QR lleva solo a la pagina.
static struct
{
   char texto[400];
   int lado; // modulos por lado (0 = no hay QR)
   uint8_t qr[qrcodegen_BUFFER_LEN_MAX];
} sQr;
static uint8_t sQrTmp[qrcodegen_BUFFER_LEN_MAX];

static void qr_preparar(const char *t)
{
   if (strcmp(t, sQr.texto) == 0) {
      return;
   }
   snprintf(sQr.texto, sizeof(sQr.texto), "%s", t);
   sQr.lado = 0;
   if (t[0] && strlen(t) < sizeof(sQr.texto) - 1
       && qrcodegen_encodeText(t, sQrTmp, sQr.qr, qrcodegen_Ecc_MEDIUM, qrcodegen_VERSION_MIN, 15,
                               qrcodegen_Mask_AUTO, true)) {
      sQr.lado = qrcodegen_getSize(sQr.qr);
   }
   WHBLogPrintf("qr: %d modulos por lado (%u letras)", sQr.lado, (unsigned)strlen(t));
}

// El QR en un cuadro de 'lado' unidades, con su margen blanco de 4 modulos. Cada modulo mide un numero entero de
// pixeles en la pantalla que se esta dibujando (TV o GamePad) y empieza en un pixel entero: asi todos quedan del
// mismo tamano y el celular lo lee sin problema.
static void qr_dibujar(float x, float y, float lado)
{
   int n = sQr.lado;
   if (n <= 0) {
      return;
   }
   int total = n + 8;
   float esc = gpu_escala();
   int px = (int)(lado * esc / (float)total);
   if (px < 1) {
      px = 1;
   }
   float m = (float)px / esc; // un modulo, en unidades virtuales
   float l = m * (float)total;
   float dx = gpu_px_x(0.0f);
   float ox = (floorf(gpu_px_x(x + (lado - l) * 0.5f)) - dx) / esc;
   float oy = floorf(gpu_px_y(y + (lado - l) * 0.5f)) / esc;
   gpu_rect(ox, oy, l, l, 0xFFFFFF, 1.0f);
   for (int fy = 0; fy < n; fy++) {
      int x0 = -1;
      for (int fx = 0; fx <= n; fx++) {
         int oscuro = fx < n && qrcodegen_getModule(sQr.qr, fx, fy);
         if (oscuro && x0 < 0) {
            x0 = fx;
         } else if (!oscuro && x0 >= 0) {
            // los modulos oscuros seguidos de una fila van en un solo rectangulo
            gpu_rect(ox + (float)(4 + x0) * m, oy + (float)(4 + fy) * m, (float)(fx - x0) * m, m, 0x000000, 1.0f);
            x0 = -1;
         }
      }
   }
}

// ---------------------------------------------------------------- lista y busqueda

// Para buscar: minusculas, sin acentos y sin espacios ni signos ("Spider-Man: Miles" -> "spidermanmiles").
static void normalizar(const char *s, char *o, size_t n)
{
   // U+00C0..U+00FF (lo que en UTF-8 empieza con C3) a la letra sin acento; '*' = no es letra
   static const char LATIN1[] = "aaaaaaaceeeeiiiidnooooo*ouuuuyts"
                                "aaaaaaaceeeeiiiidnooooo*ouuuuyty";
   const unsigned char *p = (const unsigned char *)s;
   size_t k = 0;
   while (*p && k + 1 < n) {
      unsigned c = *p++;
      if (c < 0x80) {
         c = (c >= 'A' && c <= 'Z') ? c + 32 : c;
         if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) {
            o[k++] = (char)c;
         }
      } else if (c == 0xC3 && (*p & 0xC0) == 0x80) {
         char b = LATIN1[*p++ & 0x3F];
         if (b != '*') {
            o[k++] = b;
         }
      } else if (c == 0xC2 || c == 0xE2) {
         // signos (U+0080..U+00BF) y puntuacion / simbolos como ™ o el guion largo: se saltan
         while ((*p & 0xC0) == 0x80) {
            p++;
         }
      } else {
         // otros alfabetos: tal cual
         o[k++] = (char)c;
         while ((*p & 0xC0) == 0x80 && k + 1 < n) {
            o[k++] = (char)*p++;
         }
      }
   }
   o[k] = 0;
}

static void ajustar_fila(void)
{
   int f = sUi.sel / COLUMNAS;
   if (f < sUi.fila) {
      sUi.fila = f;
   }
   if (f >= sUi.fila + FILAS) {
      sUi.fila = f - FILAS + 1;
   }
   if (sUi.fila < 0) {
      sUi.fila = 0;
   }
}

// La clave de un juego: el numero de su primera tienda (es tambien el nombre de su caratula en la SD).
static const char *clave_juego(const GfnJuego *j)
{
   return j->var[0].id;
}

// Rehace vis[] con la busqueda; el juego que estaba elegido sigue elegido si todavia aparece.
static void filtrar(void)
{
   char antes[16] = "";
   if (sUi.sel >= 0 && sUi.sel < sUi.numVis && sUi.vis[sUi.sel] < sInfo.numJuegos) {
      snprintf(antes, sizeof(antes), "%s", clave_juego(&sInfo.juegos[sUi.vis[sUi.sel]]));
   }
   char q[96];
   normalizar(sUi.busqueda, q, sizeof(q));
   sUi.numVis = 0;
   sUi.sel = 0;
   for (int i = 0; i < sInfo.numJuegos; i++) {
      if (!q[0] || strstr(sUi.normas[i], q)) {
         if (antes[0] && strcmp(clave_juego(&sInfo.juegos[i]), antes) == 0) {
            sUi.sel = sUi.numVis;
         }
         sUi.vis[sUi.numVis++] = i;
      }
   }
   sUi.fila = 0;
   ajustar_fila();
}

// La lista de juegos cambio (se cargo o se volvio a cargar).
static void lista_nueva(void)
{
   for (int i = 0; i < sInfo.numJuegos; i++) {
      normalizar(sInfo.juegos[i].nombre, sUi.normas[i], sizeof(sUi.normas[i]));
      sUi.cortos[i][0] = 0;
   }
   filtrar();
}

static void mover(int d)
{
   if (sUi.numVis <= 0) {
      return;
   }
   int n = sUi.sel + d;
   if (d == 1 || d == -1) {
      n = (n + sUi.numVis) % sUi.numVis; // a los lados da la vuelta
   } else if (n < 0) {
      n = sUi.sel; // arriba en la primera fila: se queda
   } else if (n >= sUi.numVis) {
      // abajo en la ultima fila incompleta: al ultimo juego
      n = (sUi.sel / COLUMNAS == (sUi.numVis - 1) / COLUMNAS) ? sUi.sel : sUi.numVis - 1;
   }
   sUi.sel = n;
   ajustar_fila();
}

// Corta s para que quepa en 'ancho' (con "..." al final).
static void recortar(char *o, size_t n, const char *s, float tam, float ancho)
{
   snprintf(o, n, "%s", s);
   if (texto_ancho(tam, o) <= ancho) {
      return;
   }
   size_t l = strlen(o);
   while (l > 0) {
      do {
         l--;
      } while (l > 0 && ((unsigned char)o[l] & 0xC0) == 0x80); // un caracter UTF-8 entero
      if (l + 4 > n) {
         continue;
      }
      while (l > 0 && o[l - 1] == ' ') {
         l--;
      }
      memcpy(o + l, "...", 4);
      if (texto_ancho(tam, o) <= ancho) {
         return;
      }
   }
}

// ---- teclado

enum
{
   TK_LETRA,
   TK_ESPACIO,
   TK_BORRAR,
   TK_LISTO
};

typedef struct
{
   const char *letra; // lo que escribe (TK_LETRA)
   int accion;
   int col, ancho;    // en columnas de tecla
} Tecla;

static const Tecla TECLAS0[] = {{"1", 0, 0, 1}, {"2", 0, 1, 1}, {"3", 0, 2, 1}, {"4", 0, 3, 1}, {"5", 0, 4, 1},
                                {"6", 0, 5, 1}, {"7", 0, 6, 1}, {"8", 0, 7, 1}, {"9", 0, 8, 1}, {"0", 0, 9, 1}};
static const Tecla TECLAS1[] = {{"Q", 0, 0, 1}, {"W", 0, 1, 1}, {"E", 0, 2, 1}, {"R", 0, 3, 1}, {"T", 0, 4, 1},
                                {"Y", 0, 5, 1}, {"U", 0, 6, 1}, {"I", 0, 7, 1}, {"O", 0, 8, 1}, {"P", 0, 9, 1}};
static const Tecla TECLAS2[] = {{"A", 0, 0, 1}, {"S", 0, 1, 1}, {"D", 0, 2, 1}, {"F", 0, 3, 1}, {"G", 0, 4, 1},
                                {"H", 0, 5, 1}, {"J", 0, 6, 1}, {"K", 0, 7, 1}, {"L", 0, 8, 1}, {"Ñ", 0, 9, 1}};
static const Tecla TECLAS3[] = {{"Z", 0, 0, 1}, {"X", 0, 1, 1}, {"C", 0, 2, 1}, {"V", 0, 3, 1},
                                {"B", 0, 4, 1}, {"N", 0, 5, 1}, {"M", 0, 6, 1}, {NULL, TK_BORRAR, 7, 3}};
static const Tecla TECLAS4[] = {{NULL, TK_ESPACIO, 0, 6}, {NULL, TK_LISTO, 6, 4}};
static const struct
{
   const Tecla *t;
   int n;
} FILAS_TECLADO[] = {{TECLAS0, 10}, {TECLAS1, 10}, {TECLAS2, 10}, {TECLAS3, 8}, {TECLAS4, 2}};
#define NUM_FILAS_TECLADO 5

static const Tecla *tecla_en(int fila, int col)
{
   for (int i = 0; i < FILAS_TECLADO[fila].n; i++) {
      const Tecla *t = &FILAS_TECLADO[fila].t[i];
      if (col >= t->col && col < t->col + t->ancho) {
         return t;
      }
   }
   return &FILAS_TECLADO[fila].t[0];
}

static void tecla_rect(int fila, const Tecla *t, float *x, float *y, float *w, float *h)
{
   *x = TECLADO_X + (float)t->col * (TECLA_W + TECLA_AIRE);
   *y = TECLADO_Y + (float)fila * (TECLA_H + TECLA_AIRE);
   *w = (float)t->ancho * TECLA_W + (float)(t->ancho - 1) * TECLA_AIRE;
   *h = TECLA_H;
}

static const char *tecla_texto(const Tecla *t)
{
   switch (t->accion) {
   case TK_ESPACIO:
      return T("Espacio");
   case TK_BORRAR:
      return T("Borrar");
   case TK_LISTO:
      return T("Listo");
   default:
      return t->letra;
   }
}

static void borrar_letra(void)
{
   size_t l = strlen(sUi.busqueda);
   if (!l) {
      return;
   }
   do {
      l--;
   } while (l > 0 && ((unsigned char)sUi.busqueda[l] & 0xC0) == 0x80);
   sUi.busqueda[l] = 0;
   filtrar();
}

static void pulsar_tecla(const Tecla *t)
{
   size_t l = strlen(sUi.busqueda);
   switch (t->accion) {
   case TK_LETRA:
      if (l + strlen(t->letra) < sizeof(sUi.busqueda)) {
         strcat(sUi.busqueda, t->letra);
         filtrar();
      }
      break;
   case TK_ESPACIO:
      if (l && sUi.busqueda[l - 1] != ' ' && l + 1 < sizeof(sUi.busqueda)) {
         strcat(sUi.busqueda, " ");
      }
      break;
   case TK_BORRAR:
      borrar_letra();
      break;
   case TK_LISTO:
      sUi.teclado = 0;
      break;
   }
}

// ---------------------------------------------------------------- dibujo

static void puntos(float cx, float y)
{
   int activo = (int)(sUi.cuadro / 15) % 3;
   for (int i = 0; i < 3; i++) {
      gpu_rect(cx - 40.0f + (float)i * 32.0f, y, 16.0f, 16.0f, ACENTO, i == activo ? 1.0f : 0.25f);
   }
}

static void encabezado(void)
{
   gpu_rect(0, 0, GPU_ANCHO, 88, PANEL, 1.0f);
   gpu_rect(0, 88, GPU_ANCHO, 3, ACENTO, 1.0f);
   float w = texto(48, 16, 46, ACENTO, "UForce");
   texto(48 + w + 18, 32, 24, GRIS, T("GeForce NOW en tu Wii U"));
   if (sInfo.cuenta[0]) {
      texto_derecha(1232, 16, 26, BLANCO, sInfo.cuenta);
   }
   if (sInfo.servidor[0]) {
      char r[96];
      snprintf(r, sizeof(r), T("Servidor: %s"), sInfo.servidor);
      texto_derecha(1232, 52, 18, GRIS, r);
   }
}

static void pie(const char *ayuda)
{
   gpu_rect(0, 664, GPU_ANCHO, 56, PANEL, 1.0f);
   if (ayuda) {
      texto(48, 676, 24, GRIS, ayuda);
   }
   texto_derecha(1232, 676, 24, GRIS, T("HOME: salir"));
}

static void pantalla_trabajando(void)
{
   texto_centrado(640, 290, 34, BLANCO, sInfo.paso);
   puntos(640, 370);
}

// El codigo, letra por letra con aire entre ellas, en una caja centrada en cx. Lo achica si no cabe en 'maximo'.
static void codigo_grande(float cx, float y, float maximo)
{
   float tam = 88.0f, aire = 20.0f, total = 0.0f;
   int n = (int)strlen(sInfo.codigo);
   char letra[2] = {0, 0};
   for (int intento = 0; intento < 4; intento++) {
      total = 0.0f;
      for (int i = 0; i < n; i++) {
         letra[0] = sInfo.codigo[i];
         total += texto_ancho(tam, letra) + (i ? aire : 0.0f);
      }
      if (total + 88.0f <= maximo) {
         break;
      }
      tam *= 0.8f;
      aire *= 0.8f;
   }
   float alto = texto_alto_linea(tam) + 24.0f;
   gpu_rect(cx - total * 0.5f - 44, y, total + 88, alto, PANEL2, 1.0f);
   gpu_rect(cx - total * 0.5f - 44, y + alto - 4, total + 88, 4, ACENTO, 1.0f);
   float x = cx - total * 0.5f;
   for (int i = 0; i < n; i++) {
      letra[0] = sInfo.codigo[i];
      x += texto(x, y + 12, tam, BLANCO, letra) + aire;
   }
}

// Texto centrado que se achica hasta caber en 'ancho'.
static void centrado_que_quepa(float cx, float y, float tam, float ancho, uint32_t color, const char *s)
{
   while (tam > 18.0f && texto_ancho(tam, s) > ancho) {
      tam -= 2.0f;
   }
   texto_centrado(cx, y, tam, color, s);
}

static void pantalla_codigo(void)
{
   char qr[400];
   if (sInfo.enlace[0]) {
      snprintf(qr, sizeof(qr), "%s", sInfo.enlace);
   } else {
      snprintf(qr, sizeof(qr), "https://%s", sInfo.pagina);
   }
   qr_preparar(qr);

   texto_centrado(640, 112, 34, BLANCO, T("Inicia sesión con tu cuenta de NVIDIA"));
   // a la izquierda la pagina y el codigo; a la derecha el QR
   float cx = sQr.lado ? 450.0f : 640.0f;
   float ancho = sQr.lado ? 780.0f : 1180.0f;
   centrado_que_quepa(cx, 190, 24, ancho, GRIS, T("1. En tu celular o computadora abre esta página:"));
   centrado_que_quepa(cx, 228, 44, ancho, ACENTO, sInfo.pagina);
   centrado_que_quepa(cx, 314, 24, ancho, GRIS, T("2. Escribe este código:"));
   codigo_grande(cx, 356, ancho);
   if (sQr.lado) {
      qr_dibujar(900, 170, 300);
      texto_parrafo(890, 482, 320, 20, CLARO,
                    T(sInfo.enlace[0] ? "O escanea este código con tu celular: abre la página con el código ya "
                                        "puesto."
                                      : "O escanea este código con tu celular para abrir la página."));
   }

   char linea[160];
   uint64_t ahora = gfn_ahora_ms();
   uint32_t quedan = sInfo.venceMs > ahora ? (uint32_t)((sInfo.venceMs - ahora) / 1000) : 0;
   snprintf(linea, sizeof(linea), T("Esperando a que inicies sesión. El código vence en %u:%02u."), quedan / 60,
            quedan % 60);
   texto_centrado(640, 568, 24, GRIS, linea);
   puntos(640, 620);
}

// Una caratula (o, mientras llega, un cuadro con el nombre).
static void caratula_en(int juego, float x, float y, float w, float h, int elegida, int oscura, int nombreDentro)
{
   const GfnJuego *j = &sInfo.juegos[juego];
   if (elegida) {
      gpu_rect(x - 5, y - 5, w + 10, h + 10, ACENTO, 1.0f);
   }
   GpuImagen *im = caratula(clave_juego(j), j->imagen);
   if (im) {
      gpu_imagen_dibujar(im, x, y, w, h);
      if (oscura) {
         gpu_rect(x, y, w, h, 0x000000, 0.25f); // las demas un poco mas oscuras
      }
   } else {
      gpu_rect(x, y, w, h, PANEL2, 1.0f);
      if (nombreDentro) {
         texto_parrafo(x + 10, y + 12, w - 20, 18, elegida ? BLANCO : CLARO, j->nombre);
      }
   }
}

static void pantalla_catalogo(void)
{
   char t[200];
   if (sInfo.numJuegos == 0) {
      snprintf(t, sizeof(t), T("Tu biblioteca (%d)"), 0);
      texto(48, 110, 32, BLANCO, t);
      texto_parrafo(48, 180, 1184, 28, GRIS,
                    T("Tu biblioteca de GeForce NOW está vacía. Agrega juegos en play.geforcenow.com o en la app de "
                      "GeForce NOW (o conecta tus tiendas, como Steam) y luego elige «Actualizar la lista de "
                      "juegos» en Opciones (+)."));
      return;
   }
   // arriba: el juego elegido, su tienda y donde va (o lo que se busco)
   if (sUi.busqueda[0]) {
      snprintf(t, sizeof(t), T("Resultados para «%s» (%d)"), sUi.busqueda, sUi.numVis);
   } else {
      snprintf(t, sizeof(t), T("%d de %d"), sUi.sel + 1, sUi.numVis);
   }
   float wDer = texto_derecha(1232, 108, 22, GRIS, t);
   if (sUi.numVis == 0) {
      snprintf(t, sizeof(t), T("Ningún juego coincide con «%s»"), sUi.busqueda);
      texto_centrado(640, 300, 28, GRIS, t);
      return;
   }
   const GfnJuego *elegido = &sInfo.juegos[sUi.vis[sUi.sel]];
   const char *tienda = gfn_nombre_tienda(elegido->var[elegido->elegida].tienda);
   float wTienda = texto_derecha(1232 - wDer - 28, 108, 22, ACENTO, tienda);
   char nombre[128];
   recortar(nombre, sizeof(nombre), elegido->nombre, 30, 1184 - wDer - wTienda - 60);
   texto(48, 100, 30, BLANCO, nombre);

   for (int f = 0; f < FILAS; f++) {
      for (int c = 0; c < COLUMNAS; c++) {
         int pos = (sUi.fila + f) * COLUMNAS + c;
         if (pos >= sUi.numVis) {
            break;
         }
         int i = sUi.vis[pos];
         float x = REJILLA_X + (float)c * PASO_X, y = REJILLA_Y + (float)f * PASO_Y;
         int elegida = pos == sUi.sel;
         caratula_en(i, x, y, CAR_W, CAR_H, elegida, !elegida, 1);
         if (!sUi.cortos[i][0]) {
            recortar(sUi.cortos[i], sizeof(sUi.cortos[i]), sInfo.juegos[i].nombre, 17, CAR_W);
         }
         texto(x, y + CAR_H + 7, 17, elegida ? BLANCO : GRIS, sUi.cortos[i]);
      }
   }
   // hay mas arriba / abajo
   int filasTotal = (sUi.numVis + COLUMNAS - 1) / COLUMNAS;
   if (sUi.fila > 0) {
      gpu_rect(620, REJILLA_Y - 12, 40, 4, GRIS, 0.8f);
   }
   if (sUi.fila + FILAS < filasTotal) {
      gpu_rect(620, 650, 40, 4, GRIS, 0.8f);
   }
}

static void pantalla_ficha(void)
{
   const GfnJuego *j = &sInfo.juegos[sUi.vis[sUi.sel]];
   gpu_rect(0, 91, GPU_ANCHO, 573, 0x000000, 0.7f);
   gpu_rect(FICHA_X, FICHA_Y, FICHA_W, FICHA_H, PANEL, 1.0f);
   gpu_rect(FICHA_X, FICHA_Y, FICHA_W, 4, ACENTO, 1.0f);
   caratula_en(sUi.vis[sUi.sel], FICHA_X + 30, FICHA_Y + 30, 200, 300, 0, 0, 1);

   float y = FICHA_Y + 28;
   y += texto_parrafo(FICHA_TEXTO, y, 610, 32, BLANCO, j->nombre) + 18;
   texto(FICHA_TEXTO, y, 22, GRIS, T("En tu biblioteca desde:"));
   y += 36;
   sUi.fichaTiendasY = y;
   for (int k = 0; k < j->numVariantes; k++) {
      const GfnVariante *v = &j->var[k];
      int elegida = k == sUi.fichaVar;
      if (elegida) {
         gpu_rect(FICHA_TEXTO - 10, y, 620, TIENDA_ALTO - 6, PANEL2, 1.0f);
         gpu_rect(FICHA_TEXTO - 10, y, 5, TIENDA_ALTO - 6, ACENTO, 1.0f);
      }
      texto(FICHA_TEXTO + 8, y + 6, 24, elegida ? BLANCO : CLARO, gfn_nombre_tienda(v->tienda));
      char d[64];
      snprintf(d, sizeof(d), v->jugado ? T("ya jugado · ID %s") : T("ID %s"), v->id);
      texto_derecha(FICHA_TEXTO + 600, y + 9, 20, GRIS, d);
      y += TIENDA_ALTO;
   }
   texto_parrafo(FICHA_X + 30, FICHA_Y + FICHA_H - 110, FICHA_W - 60, 22, CLARO,
                 T("En el juego, el GamePad y los controles Pro son un mando de Xbox: el botón de abajo (B) es la A "
                   "de Xbox. Mantén - y + para salir."));
}

static void pantalla_teclado(void)
{
   // la caja de la busqueda
   gpu_rect(TECLADO_X, 100, 832, 54, PANEL2, 1.0f);
   gpu_rect(TECLADO_X, 150, 832, 4, ACENTO, 1.0f);
   char t[96];
   if (sUi.numVis == 1) {
      snprintf(t, sizeof(t), "%s", T("1 juego"));
   } else {
      snprintf(t, sizeof(t), T("%d juegos"), sUi.numVis);
   }
   texto_derecha(TECLADO_X + 816, 114, 22, GRIS, t);
   if (sUi.busqueda[0]) {
      float w = texto(TECLADO_X + 16, 108, 30, BLANCO, sUi.busqueda);
      if ((sUi.cuadro / 30) % 2 == 0) {
         gpu_rect(TECLADO_X + 20 + w, 110, 3, 34, ACENTO, 1.0f); // cursor
      }
   } else {
      texto(TECLADO_X + 16, 110, 26, GRIS, T("Escribe parte del nombre"));
   }

   // los primeros que coinciden
   if (sUi.numVis == 0) {
      snprintf(t, sizeof(t), T("Ningún juego coincide con «%s»"), sUi.busqueda);
      texto_centrado(640, 236, 26, GRIS, t);
   } else {
      for (int k = 0; k < 8 && k < sUi.numVis; k++) {
         caratula_en(sUi.vis[k], 214.0f + (float)k * 108.0f, 174, 96, 144, 0, 0, 0);
      }
   }

   // el teclado
   gpu_rect(0, 360, GPU_ANCHO, 304, PANEL, 1.0f);
   for (int f = 0; f < NUM_FILAS_TECLADO; f++) {
      for (int i = 0; i < FILAS_TECLADO[f].n; i++) {
         const Tecla *k = &FILAS_TECLADO[f].t[i];
         float x, y, w, h;
         tecla_rect(f, k, &x, &y, &w, &h);
         int elegida = f == sUi.tfila && k == tecla_en(sUi.tfila, sUi.tcol);
         gpu_rect(x, y, w, h, elegida ? ACENTO : PANEL2, 1.0f);
         float tam = k->accion == TK_LETRA ? 28.0f : 22.0f;
         texto_centrado(x + w * 0.5f, y + (h - texto_alto_linea(tam)) * 0.5f, tam, BLANCO, tecla_texto(k));
      }
   }
}

static void pantalla_opciones(void)
{
   gpu_rect(0, 91, GPU_ANCHO, 573, 0x000000, 0.6f);
   gpu_rect(290, 160, 700, 330, PANEL, 1.0f);
   gpu_rect(290, 160, 700, 4, ACENTO, 1.0f);
   texto(320, 182, 34, BLANCO, T("Opciones"));
   texto_derecha(966, 194, 22, GRIS, "UForce " VERSION);
   for (int i = 0; i < NUM_OPCIONES; i++) {
      float y = OPC_Y + (float)i * OPC_PASO;
      int elegida = i == sUi.opcion;
      if (elegida) {
         gpu_rect(310, y, 660, OPC_ALTO, PANEL2, 1.0f);
         gpu_rect(310, y, 6, OPC_ALTO, ACENTO, 1.0f);
      }
      uint32_t color = elegida ? BLANCO : CLARO;
      switch (i) {
      case OPC_IDIOMA: {
         texto(336, y + 12, 26, color, T("Idioma"));
         char l[64];
         snprintf(l, sizeof(l), "<   %s   >", idioma_nombre(idioma_actual()));
         texto_derecha(950, y + 12, 26, elegida ? ACENTO : GRIS, l);
         break;
      }
      case OPC_ACTUALIZAR:
         texto(336, y + 12, 26, color, T("Actualizar la lista de juegos"));
         break;
      case OPC_CERRAR:
         texto(336, y + 12, 26, gfn_ahora_ms() < sUi.cerrarHasta ? ROJO : color, T("Cerrar sesión"));
         break;
      }
   }
}

static void pantalla_error(void)
{
   texto_centrado(640, 160, 38, ROJO, sInfo.error);
   texto_parrafo(140, 240, 1000, 26, GRIS, sInfo.detalle);
   texto_centrado(640, 560, 28, BLANCO, T("Presiona A para intentar de nuevo"));
}

static void pantalla_preparando(void)
{
   centrado_que_quepa(640, 170, 40, 1180, BLANCO, sInfo.juego);
   texto_centrado(640, 270, 30, CLARO, sInfo.paso);
   if (sInfo.fila > 0) {
      char l[96];
      snprintf(l, sizeof(l), T("Tu lugar en la fila: %d"), sInfo.fila);
      texto_centrado(640, 326, 34, ACENTO, l);
   }
   puntos(640, 400);
   if (sInfo.lugarJuego[0]) {
      char l[128];
      snprintf(l, sizeof(l), T("Servidor del juego: %s"), sInfo.lugarJuego);
      texto_centrado(640, 470, 22, GRIS, l);
   } else {
      texto_centrado(640, 470, 22, GRIS, T("Con la cuenta gratis puede haber fila y un anuncio antes de jugar."));
   }
}

static void pantalla_fin(void)
{
   centrado_que_quepa(640, 130, 30, 1180, GRIS, sInfo.juego);
   texto_centrado(640, 190, 38, sInfo.detalle[0] ? ROJO : BLANCO, sInfo.error);
   texto_parrafo(140, 270, 1000, 26, GRIS, sInfo.detalle);
   texto_centrado(640, 560, 28, BLANCO, T("Presiona A para volver a la lista"));
}

// Lo que va encima del video: avisos al empezar, la barra de "saliendo" y los numeros (si se piden).
static void encima_del_video(void)
{
   uint64_t ahora = gfn_ahora_ms();
   if (!sVideo.cuadro) {
      texto_centrado(640, 330, 30, CLARO, T("Conectando el video..."));
      puntos(640, 390);
   }
   tj_dibujar(ahora);
   if (sUi.salirDesde) {
      float p = (float)(ahora - sUi.salirDesde) / (float)SALIR_MS;
      gpu_rect(340, 300, 600, 120, 0x000000, 0.8f);
      texto_centrado(640, 318, 28, BLANCO, T("Saliendo del juego..."));
      gpu_rect(380, 376, 520, 14, PANEL2, 1.0f);
      gpu_rect(380, 376, 520 * (p > 1.0f ? 1.0f : p), 14, ACENTO, 1.0f);
   } else if (ahora - sUi.jugandoDesde < 8000 && !tj_abierto()) {
      gpu_rect(200, 596, 880, 96, 0x000000, 0.7f);
      texto_centrado(640, 607, 24, CLARO, T("Mantén - y + para salir del juego"));
      texto_centrado(640, 649, 22, CLARO, T("La pantalla táctil es un ratón: toca para el clic, deja el dedo quieto "
                                            "para el clic derecho"));
   }
   if (sDrc && sInfo.estado == GFN_JUGANDO) {
      botones_tactiles();
   }
   // la imagen se quedo detenida: la conexion se corto y partida.c espera a que vuelva sola (hasta unos 20 s)
   StSalud sa;
   stream_salud(&sa);
   if (sVideo.cuadro && sInfo.estado == GFN_JUGANDO && sa.sinVideoMs >= SIN_VIDEO_AVISO_MS && !sUi.salirDesde) {
      gpu_rect(190, 300, 900, 110, 0x000000, 0.8f);
      texto_centrado(640, 316, 28, AMARILLO, T("La conexión se cortó. Esperando a que vuelva..."));
      puntos(640, 370);
   }
   int64_t quedan = tiempo_restante(ahora);
   if (quedan > 0 && quedan <= 60000) {
      char l[96];
      snprintf(l, sizeof(l), T("La sesión termina en %d s"), (int)((quedan + 999) / 1000));
      gpu_rect(900, 16, 364, 44, 0x000000, 0.7f);
      texto_centrado(1082, 24, 24, AMARILLO, l);
   }
   if (sUi.verEstad) {
      PcEstad s;
      uint32_t cola, desbordes;
      stream_estad(&s, &cola, &desbordes);
      char l[160];
      gpu_rect(16, 16, 660, 270, 0x000000, 0.65f);
      snprintf(l, sizeof(l), T("%.0f fps   decodificar %.1f ms (máx %.1f)   errores %u"), sVideo.fps,
               sVideo.msDecodificar, sVideo.msMax, (unsigned)sVideo.errores);
      texto(28, 24, 20, BLANCO, l);
      snprintf(l, sizeof(l), T("%.1f Mbps   paquetes %u   tirados %u   NACK %u (recuperados %u)"), sVideo.mbps,
               (unsigned)s.paqVideo, (unsigned)s.tirados, (unsigned)s.nacks, (unsigned)s.recuperados);
      texto(28, 54, 20, BLANCO, l);
      snprintf(l, sizeof(l), T("RTX %u (relleno %u)   transport-cc %u   PLI %u"), (unsigned)s.rtx,
               (unsigned)s.rtxRelleno, (unsigned)s.twcc, (unsigned)s.plis);
      texto(28, 84, 20, BLANCO, l);
      snprintf(l, sizeof(l), T("ida y vuelta %u ms   cola %u   desbordes %u"), (unsigned)s.rttMs, (unsigned)cola,
               (unsigned)desbordes);
      texto(28, 114, 20, BLANCO, l);
      StEstadExtra x;
      stream_estad_extra(&x);
      snprintf(l, sizeof(l), T("audio %s   paquetes %u   perdidos %u   colchón %u ms"),
               x.audio.activo ? T("tocando") : T("callado"), (unsigned)x.audio.paquetes, (unsigned)x.audio.perdidos,
               (unsigned)x.audio.profundidadMs);
      texto(28, 144, 20, BLANCO, l);
      snprintf(l, sizeof(l), T("control v%d   informes %u (esperaron %u)   vibraciones %u"), x.version,
               (unsigned)x.informes, (unsigned)x.saltados, (unsigned)x.vibraciones);
      texto(28, 174, 20, BLANCO, l);
      snprintf(l, sizeof(l), T("teclas %u   clics %u   movimientos del ratón %u"), (unsigned)x.teclas,
               (unsigned)x.clics, (unsigned)x.movimientos);
      texto(28, 204, 20, BLANCO, l);
      if (sInfo.sesionDesdeMs) {
         unsigned s = (unsigned)((ahora - sInfo.sesionDesdeMs) / 1000);
         int k = snprintf(l, sizeof(l), T("sesión %u:%02u:%02u"), s / 3600, s / 60 % 60, s % 60);
         if (quedan >= 0) {
            unsigned q = (unsigned)(quedan / 1000);
            snprintf(l + k, sizeof(l) - (size_t)k, T("   quedan %u:%02u:%02u%s"), q / 3600, q / 60 % 60, q % 60,
                     sUi.finServidorMs ? T(" (aviso de GeForce NOW)") : T(" (cuenta gratis)"));
         }
         texto(28, 234, 20, BLANCO, l);
      }
   }
}

// El video con su proporcion: si no es 16:9 (Crash Bandicoot cambia a 1152x720, que es 16:10), centrado y con barras
// negras a los lados o arriba y abajo, en vez de estirado. Se dibuja igual en la TV y en el GamePad (los dos 16:9).
static void video_con_barras(const FrameNV12 *f)
{
   static int sAnchoAntes, sAltoAntes;
   int vw = (int)(f->width - f->cropLeft - f->cropRight);
   int vh = (int)(f->height - f->cropTop - f->cropBottom);
   float x, y, w, h;
   encuadrar(vw, vh, GPU_ANCHO, GPU_ALTO, &x, &y, &w, &h);
   if (vw != sAnchoAntes || vh != sAltoAntes) {
      sAnchoAntes = vw;
      sAltoAntes = vh;
      if (w < GPU_ANCHO || h < GPU_ALTO) {
         WHBLogPrintf("video: %dx%d no es 16:9: se dibuja en %.0fx%.0f desde (%.0f, %.0f) con barras negras", vw, vh, w,
                      h, x, y);
      } else {
         WHBLogPrintf("video: %dx%d llena la pantalla", vw, vh);
      }
   }
   if (w < GPU_ANCHO || h < GPU_ALTO) {
      gpu_rect(0, 0, GPU_ANCHO, GPU_ALTO, 0x000000, 1.0f); // debajo del video: lo que quede a la vista son las barras
   }
   gpu_video(f, x, y, w, h);
}

static void dibujar(void)
{
   // el video se ve en cuanto llega (el hilo de red pasa a GFN_JUGANDO un momento despues)
   int conVideo = sVideo.cuadro && stream_estado(NULL, 0) == ST_JUGANDO;
   if (sInfo.estado == GFN_JUGANDO || (sInfo.estado == GFN_PREPARANDO && conVideo)) {
      if (sVideo.cuadro) {
         video_con_barras(sVideo.cuadro);
      }
      encima_del_video();
      if (gfn_ahora_ms() < sUi.avisoHasta) {
         gpu_rect(140, 594, 1000, 54, 0x000000, 0.85f);
         texto_centrado(640, 605, 26, AMARILLO, sUi.aviso);
      }
      return;
   }
   encabezado();
   switch (sInfo.estado) {
   case GFN_TRABAJANDO:
      pantalla_trabajando();
      pie(NULL);
      break;
   case GFN_CODIGO:
      pantalla_codigo();
      pie(NULL);
      break;
   case GFN_LISTO:
      if (sUi.teclado) {
         pantalla_teclado();
         pie(T("A: escribir     B: borrar     +: listo"));
      } else {
         pantalla_catalogo();
         if (sUi.opciones) {
            pantalla_opciones();
            pie(T("A: elegir     B: volver"));
         } else if (sUi.ficha) {
            pantalla_ficha();
            const GfnJuego *j = &sInfo.juegos[sUi.vis[sUi.sel]];
            pie(j->numVariantes > 1 ? T("A: jugar     Arriba/Abajo: tienda     B: volver")
                                    : T("A: jugar     B: volver"));
         } else {
            pie(sUi.busqueda[0] ? T("A: ver     Y: buscar     B: quitar la búsqueda     +: opciones")
                                : T("A: ver     Y: buscar     +: opciones"));
         }
      }
      break;
   case GFN_ERROR:
      pantalla_error();
      if (sUi.opciones) {
         pantalla_opciones();
         pie(T("A: elegir     B: volver"));
      } else {
         pie(T("A: reintentar     X: cerrar sesión     +: opciones"));
      }
      break;
   case GFN_PREPARANDO:
      pantalla_preparando();
      pie(T("B: cancelar"));
      break;
   case GFN_JUGANDO: // (arriba)
      break;
   case GFN_FIN_JUEGO:
      pantalla_fin();
      pie(T("A: volver"));
      break;
   }
   if (gfn_ahora_ms() < sUi.avisoHasta) {
      gpu_rect(140, 594, 1000, 54, 0x000000, 0.85f);
      texto_centrado(640, 605, 26, AMARILLO, sUi.aviso);
   }
}

// ---------------------------------------------------------------- controles Pro

// Los controles Pro de Wii U (hasta 4) hacen lo mismo que el GamePad: sus botones se juntan con los del GamePad
// (tienen los mismos nombres y lugares) y en el juego cuenta la palanca que mas se mueva. La pantalla tactil es solo
// del GamePad.
#define MANDOS_PRO 4

static struct
{
   int conectado;
   uint32_t hold;      // botones (WPAD_PRO_*)
   KPADVec2D izq, der; // palancas, de -1 a 1
   int motor;          // el motor esta prendido
} sPro[MANDOS_PRO];

static const struct
{
   uint32_t pro, vpad;
} PRO_A_VPAD[] = {
   {WPAD_PRO_BUTTON_A, VPAD_BUTTON_A},         {WPAD_PRO_BUTTON_B, VPAD_BUTTON_B},
   {WPAD_PRO_BUTTON_X, VPAD_BUTTON_X},         {WPAD_PRO_BUTTON_Y, VPAD_BUTTON_Y},
   {WPAD_PRO_BUTTON_UP, VPAD_BUTTON_UP},       {WPAD_PRO_BUTTON_DOWN, VPAD_BUTTON_DOWN},
   {WPAD_PRO_BUTTON_LEFT, VPAD_BUTTON_LEFT},   {WPAD_PRO_BUTTON_RIGHT, VPAD_BUTTON_RIGHT},
   {WPAD_PRO_TRIGGER_L, VPAD_BUTTON_L},        {WPAD_PRO_TRIGGER_R, VPAD_BUTTON_R},
   {WPAD_PRO_TRIGGER_ZL, VPAD_BUTTON_ZL},      {WPAD_PRO_TRIGGER_ZR, VPAD_BUTTON_ZR},
   {WPAD_PRO_BUTTON_PLUS, VPAD_BUTTON_PLUS},   {WPAD_PRO_BUTTON_MINUS, VPAD_BUTTON_MINUS},
   {WPAD_PRO_BUTTON_STICK_L, VPAD_BUTTON_STICK_L}, {WPAD_PRO_BUTTON_STICK_R, VPAD_BUTTON_STICK_R},
};

static void mandos_pro_leer(void)
{
   for (int c = 0; c < MANDOS_PRO; c++) {
      WPADExtensionType tipo = 0;
      WPADError e = WPADProbe((WPADChan)c, &tipo);
      if (e == WPAD_ERROR_NOT_READY) {
         continue; // ocupado: se queda lo de antes
      }
      if (e != WPAD_ERROR_NONE || tipo != WPAD_EXT_PRO_CONTROLLER) {
         if (sPro[c].conectado) {
            WHBLogPrintf("control Pro %d desconectado", c + 1);
         }
         memset(&sPro[c], 0, sizeof(sPro[c]));
         continue;
      }
      if (!sPro[c].conectado) {
         WHBLogPrintf("control Pro %d conectado", c + 1);
         sPro[c].conectado = 1;
      }
      KPADStatus k;
      KPADError err = KPAD_ERROR_OK;
      if (KPADReadEx((KPADChan)c, &k, 1, &err) > 0 && err == KPAD_ERROR_OK
          && k.extensionType == WPAD_EXT_PRO_CONTROLLER) {
         sPro[c].hold = k.pro.hold;
         sPro[c].izq = k.pro.leftStick;
         sPro[c].der = k.pro.rightStick;
      } // sin muestra nueva: se queda lo de antes
   }
}

static float magnitud(float x, float y)
{
   return x * x + y * y;
}

// Junta los controles Pro con lo que se leyo del GamePad, como si fueran un solo control.
static void juntar_pro(VPADStatus *st)
{
   static uint32_t antes; // botones de los controles Pro en el cuadro anterior (con los nombres del GamePad)
   uint32_t hold = 0;
   for (int c = 0; c < MANDOS_PRO; c++) {
      if (!sPro[c].conectado) {
         continue;
      }
      for (unsigned i = 0; i < sizeof(PRO_A_VPAD) / sizeof(PRO_A_VPAD[0]); i++) {
         if (sPro[c].hold & PRO_A_VPAD[i].pro) {
            hold |= PRO_A_VPAD[i].vpad;
         }
      }
      // la palanca izquierda tambien mueve por los menus, como la del GamePad
      const KPADVec2D *iz = &sPro[c].izq, *de = &sPro[c].der;
      if (iz->y > 0.5f) {
         hold |= VPAD_STICK_L_EMULATION_UP;
      } else if (iz->y < -0.5f) {
         hold |= VPAD_STICK_L_EMULATION_DOWN;
      }
      if (iz->x < -0.5f) {
         hold |= VPAD_STICK_L_EMULATION_LEFT;
      } else if (iz->x > 0.5f) {
         hold |= VPAD_STICK_L_EMULATION_RIGHT;
      }
      if (magnitud(iz->x, iz->y) > magnitud(st->leftStick.x, st->leftStick.y)) {
         st->leftStick.x = iz->x;
         st->leftStick.y = iz->y;
      }
      if (magnitud(de->x, de->y) > magnitud(st->rightStick.x, st->rightStick.y)) {
         st->rightStick.x = de->x;
         st->rightStick.y = de->y;
      }
   }
   st->hold |= hold;
   st->trigger |= hold & ~antes;
   st->release |= antes & ~hold;
   antes = hold;
}

// El motor del control Pro solo prende o apaga: la fuerza se imita prendiendolo de 1 a 4 de cada 4 cuadros.
static void vibrar_pro(int activo, float fuerza)
{
   static uint32_t cuadro;
   cuadro++;
   int encendidos = 1 + (int)(fuerza * 3.0f + 0.5f);
   int prendido = activo && (int)(cuadro % 4) < encendidos;
   for (int c = 0; c < MANDOS_PRO; c++) {
      if (sPro[c].conectado && sPro[c].motor != prendido) {
         WPADControlMotor((WPADChan)c, prendido);
         sPro[c].motor = prendido;
      }
   }
}

static void mandos_pro_parar(void)
{
   for (int c = 0; c < MANDOS_PRO; c++) {
      if (sPro[c].motor) {
         WPADControlMotor((WPADChan)c, FALSE);
         sPro[c].motor = 0;
      }
   }
}

// ---------------------------------------------------------------- botones

enum
{
   DIR_ARRIBA = 1,
   DIR_ABAJO = 2,
   DIR_IZQ = 4,
   DIR_DER = 8
};

// Cruz o palanca izquierda, con repeticion si se mantiene (400 ms y luego cada 90 ms).
static int direcciones(const VPADStatus *st, uint64_t ahora)
{
   static const uint32_t MASCARAS[4] = {
      VPAD_BUTTON_UP | VPAD_STICK_L_EMULATION_UP, VPAD_BUTTON_DOWN | VPAD_STICK_L_EMULATION_DOWN,
      VPAD_BUTTON_LEFT | VPAD_STICK_L_EMULATION_LEFT, VPAD_BUTTON_RIGHT | VPAD_STICK_L_EMULATION_RIGHT};
   static uint64_t desde, ultima;
   int d = 0, sostenida = 0;
   for (int i = 0; i < 4; i++) {
      if (st->trigger & MASCARAS[i]) {
         d |= 1 << i;
      }
      if (st->hold & MASCARAS[i]) {
         sostenida |= 1 << i;
      }
   }
   if (d) {
      desde = ultima = ahora;
   } else if (sostenida && ahora - desde > 400 && ahora - ultima > 90) {
      ultima = ahora;
      d = sostenida;
   }
   return d;
}

// Donde se toco la pantalla del GamePad (en coordenadas de 1280x720), solo al empezar a tocar. 1 si se toco.
static int toque(const VPADStatus *st, float *x, float *y)
{
   int toca = st->tpNormal.touched != 0;
   int nuevo = toca && !sUi.tocando;
   sUi.tocando = toca;
   if (!nuevo) {
      return 0;
   }
   VPADTouchData p;
   VPADGetTPCalibratedPointEx(VPAD_CHAN_0, VPAD_TP_1280X720, &p, &st->tpNormal);
   if (p.validity != VPAD_VALID) {
      return 0;
   }
   *x = (float)p.x;
   *y = (float)p.y;
   return 1;
}

static void abrir_ficha(int pos)
{
   if (pos < 0 || pos >= sUi.numVis) {
      return;
   }
   const GfnJuego *j = &sInfo.juegos[sUi.vis[pos]];
   sUi.sel = pos;
   sUi.ficha = 1;
   sUi.fichaVar = j->elegida;
   WHBLogPrintf("ficha: %s (%d tiendas; %s %s)", j->nombre, j->numVariantes, j->var[j->elegida].tienda,
                j->var[j->elegida].id);
}

static void jugar(void)
{
   const GfnJuego *j = &sInfo.juegos[sUi.vis[sUi.sel]];
   const GfnVariante *v = &j->var[sUi.fichaVar];
   if (!sVideo.ok) {
      avisar(T("El decodificador de video de la consola no abrió (ver el registro)"), 4000);
      return;
   }
   WHBLogPrintf("jugar %s: %s, appId %s", j->nombre, v->tienda, v->id);
   sUi.ficha = 0;
   gfn_jugar(sUi.vis[sUi.sel], sUi.fichaVar);
}

static int16_t eje(float v)
{
   if (v > 1.0f) {
      v = 1.0f;
   } else if (v < -1.0f) {
      v = -1.0f;
   }
   return (int16_t)(v * 32767.0f);
}

// El GamePad (con los controles Pro ya juntados) como mando de Xbox, por posicion, como en GreenU: el boton de abajo
// (B en la Wii U) es la A de Xbox, el de la derecha (A) es la B, el de la izquierda (Y) es la X y el de arriba (X)
// es la Y. + es Menu, - es Vista y ZL/ZR son los gatillos (todo o nada: en la Wii U no son analogicos).
static void mando_xbox(const VPADStatus *st, EnMando *m)
{
   static const struct
   {
      uint32_t wiiu;
      uint16_t xbox;
   } tabla[] = {
      {VPAD_BUTTON_B, EN_A},          {VPAD_BUTTON_A, EN_B},          {VPAD_BUTTON_Y, EN_X},
      {VPAD_BUTTON_X, EN_Y},          {VPAD_BUTTON_L, EN_LB},         {VPAD_BUTTON_R, EN_RB},
      {VPAD_BUTTON_UP, EN_ARRIBA},    {VPAD_BUTTON_DOWN, EN_ABAJO},   {VPAD_BUTTON_LEFT, EN_IZQUIERDA},
      {VPAD_BUTTON_RIGHT, EN_DERECHA}, {VPAD_BUTTON_PLUS, EN_MENU},   {VPAD_BUTTON_MINUS, EN_VISTA},
      {VPAD_BUTTON_STICK_L, EN_LS},   {VPAD_BUTTON_STICK_R, EN_RS},
   };
   memset(m, 0, sizeof(*m));
   for (unsigned i = 0; i < sizeof(tabla) / sizeof(tabla[0]); i++) {
      if (st->hold & tabla[i].wiiu) {
         m->botones |= tabla[i].xbox;
      }
   }
   m->lt = (st->hold & VPAD_BUTTON_ZL) ? 255 : 0;
   m->rt = (st->hold & VPAD_BUTTON_ZR) ? 255 : 0;
   m->lx = eje(st->leftStick.x);
   m->ly = eje(st->leftStick.y);
   m->rx = eje(st->rightStick.x);
   m->ry = eje(st->rightStick.y);
}

// Durante la partida los controles van al juego; mantener - y + sale (esa combinacion no le llega al juego) y tocar
// la pantalla del GamePad muestra u oculta los numeros de la conexion.
// ---------------------------------------------------------------- el raton y el teclado del juego

// La pantalla del GamePad es un panel tactil como el de una laptop: el dedo mueve el puntero (relativo: no importa
// donde se toque), tocar y soltar sin moverlo es el clic izquierdo y dejar el dedo quieto un momento, el derecho.
// Arriba a la derecha (solo en el GamePad) estan los botones que abren el teclado y los numeros de la conexion.
#define RATON_GANANCIA 1.5f  // pixeles del juego por pixel de la pantalla (de 1280x720)
#define RATON_QUIETO 12.0f   // lo que el dedo puede temblar en un toque sin que cuente como movimiento
#define RATON_DERECHO_MS 650 // dedo quieto este tiempo: clic derecho
#define BOTON_W 160.0f
#define BOTON_H 54.0f
#define BOTON_Y 12.0f
#define BOTON_X(i) (GPU_ANCHO - 12.0f - (float)(2 - (i)) * BOTON_W - (float)(1 - (i)) * 10.0f) // 0 teclado, 1 numeros

static struct
{
   int activo;   // hay un dedo en la pantalla
   int ocupado;  // el toque empezo en un boton o en el teclado: no mueve el raton hasta soltar
   int moviendo; // ya se movio mas de RATON_QUIETO
   int derecho;  // ya hizo el clic derecho
   float x0, y0, x, y, restoX, restoY;
   uint64_t desde;
} sRaton;

static uint32_t sTapados; // botones que se usaron en el teclado: no le llegan al juego hasta soltarlos

static int boton_tactil_en(float x, float y)
{
   for (int i = 0; i < 2; i++) {
      if (x >= BOTON_X(i) && x < BOTON_X(i) + BOTON_W && y >= BOTON_Y && y < BOTON_Y + BOTON_H) {
         return i;
      }
   }
   return -1;
}

static void botones_tactiles(void)
{
   static const char *NOMBRES[2] = {"Teclado", "Números"};
   for (int i = 0; i < 2; i++) {
      int prendido = i == 0 ? tj_abierto() : sUi.verEstad;
      gpu_rect(BOTON_X(i), BOTON_Y, BOTON_W, BOTON_H, prendido ? ACENTO : 0x000000, prendido ? 0.85f : 0.45f);
      texto_centrado(BOTON_X(i) + BOTON_W * 0.5f, BOTON_Y + (BOTON_H - texto_alto_linea(22)) * 0.5f, 22,
                     prendido ? BLANCO : CLARO, T(NOMBRES[i]));
   }
}

static void raton_soltar_todo(void)
{
   memset(&sRaton, 0, sizeof(sRaton));
}

static void raton_tactil(const VPADStatus *st, uint64_t ahora)
{
   if (!st->tpNormal.touched) {
      if (sRaton.activo && !sRaton.ocupado && !sRaton.moviendo && !sRaton.derecho) {
         stream_raton_boton(EN_RATON_IZQ, 1);
         stream_raton_boton(EN_RATON_IZQ, 0);
      }
      sRaton.activo = 0;
      return;
   }
   VPADTouchData p;
   VPADGetTPCalibratedPointEx(VPAD_CHAN_0, VPAD_TP_1280X720, &p, &st->tpNormal);
   if (p.validity != VPAD_VALID) {
      return; // una muestra mala en medio del toque: se espera la siguiente
   }
   float x = (float)p.x, y = (float)p.y;
   if (!sRaton.activo) {
      raton_soltar_todo();
      sRaton.activo = 1;
      sRaton.desde = ahora;
      sRaton.x0 = sRaton.x = x;
      sRaton.y0 = sRaton.y = y;
      int b = boton_tactil_en(x, y);
      if (b == 0) {
         if (tj_abierto()) {
            tj_cerrar();
         } else {
            tj_abrir();
         }
         sRaton.ocupado = 1;
      } else if (b == 1) {
         sUi.verEstad = !sUi.verEstad;
         sRaton.ocupado = 1;
      } else if (tj_tocar(x, y, ahora)) {
         sRaton.ocupado = 1;
      }
      return;
   }
   if (sRaton.ocupado) {
      return;
   }
   if (!sRaton.moviendo) {
      if (fabsf(x - sRaton.x0) + fabsf(y - sRaton.y0) <= RATON_QUIETO) {
         if (!sRaton.derecho && ahora - sRaton.desde >= RATON_DERECHO_MS) {
            sRaton.derecho = 1;
            stream_raton_boton(EN_RATON_DER, 1);
            stream_raton_boton(EN_RATON_DER, 0);
         }
         return;
      }
      sRaton.moviendo = 1; // y el movimiento cuenta desde donde empezo el toque
   }
   float dx = (x - sRaton.x) * RATON_GANANCIA + sRaton.restoX;
   float dy = (y - sRaton.y) * RATON_GANANCIA + sRaton.restoY;
   sRaton.x = x;
   sRaton.y = y;
   int ix = (int)dx, iy = (int)dy;
   sRaton.restoX = dx - (float)ix;
   sRaton.restoY = dy - (float)iy;
   if (ix || iy) {
      stream_raton_mover(ix, iy);
   }
}

static void botones_juego(const VPADStatus *st, uint64_t ahora)
{
   const uint32_t SALIR = VPAD_BUTTON_MINUS | VPAD_BUTTON_PLUS;
   raton_tactil(st, ahora);
   sUi.tocando = st->tpNormal.touched != 0; // para que al volver a la lista un toque que sigue no cuente como nuevo
   // con el teclado abierto los botones son del teclado y al juego le llega el control suelto
   VPADStatus c = *st;
   if (tj_abierto()) {
      int d = direcciones(st, ahora);
      tj_botones(st->trigger, d & DIR_ARRIBA, d & DIR_ABAJO, d & DIR_IZQ, d & DIR_DER, ahora);
      sTapados = st->hold;
   } else {
      sTapados &= st->hold;
   }
   c.hold &= ~sTapados;
   EnMando m;
   mando_xbox(&c, &m);
   if ((st->hold & SALIR) == SALIR) {
      m.botones &= (uint16_t)~(EN_MENU | EN_VISTA);
   }
   if (tj_abierto()) {
      memset(&m, 0, sizeof(m));
   }
   stream_mando(&m);
   if ((st->hold & SALIR) == SALIR) {
      if (!sUi.salirDesde) {
         sUi.salirDesde = ahora;
      } else if (ahora - sUi.salirDesde >= SALIR_MS) {
         sUi.salirDesde = 0;
         WHBLogPrint("saliendo del juego (- y +)");
         gfn_dejar();
      }
   } else {
      sUi.salirDesde = 0;
   }
}

// ---------------------------------------------------------------- vibracion

// El juego manda la fuerza de los dos motores del mando de Xbox y vibra hasta la siguiente orden
// (stream_tomar_vibracion). El GamePad tiene un solo motor que solo prende o apaga, con un patron de hasta 120 bits a
// 120 Hz (VPADControlMotor, 1 s): la fuerza se imita con la proporcion de bits prendidos y el patron se vuelve a
// mandar antes de que se acabe. Por si la orden de parar nunca llega, nada vibra mas de VIBRAR_MAX_MS seguidos.
#define VIBRAR_MAX_MS 20000

static struct
{
   uint64_t hasta, siguiente; // 0 = quieto
   float fuerza;              // 0..1
} sVib;

static void vibracion_parar(void)
{
   if (sVib.hasta) {
      VPADStopMotor(VPAD_CHAN_0);
      sVib.hasta = 0;
   }
}

static void vibrar_gamepad(uint64_t ahora, int jugando)
{
   if (!jugando) {
      vibracion_parar();
      return;
   }
   StVibracion v;
   if (stream_tomar_vibracion(&v)) {
      float f = (float)(v.fuerte > v.debil ? v.fuerte : v.debil) / 65535.0f;
      if (f < 0.02f) {
         vibracion_parar();
      } else {
         sVib.fuerza = f;
         sVib.hasta = ahora + VIBRAR_MAX_MS;
         sVib.siguiente = ahora;
      }
   }
   if (!sVib.hasta) {
      return;
   }
   if (ahora >= sVib.hasta) {
      vibracion_parar();
      return;
   }
   if (ahora >= sVib.siguiente) {
      uint64_t resto = sVib.hasta - ahora;
      int bits = (int)(resto * 120 / 1000);
      bits = bits < 1 ? 1 : bits > 120 ? 120 : bits;
      // de 30 % (lo minimo que se siente) a 100 % de bits prendidos, repartidos parejo
      float proporcion = 0.3f + 0.7f * sVib.fuerza, acumulado = 0.0f;
      uint8_t patron[15] = {0};
      for (int i = 0; i < bits; i++) {
         acumulado += proporcion;
         if (acumulado >= 1.0f) {
            acumulado -= 1.0f;
            patron[i / 8] |= (uint8_t)(0x80 >> (i % 8));
         }
      }
      VPADControlMotor(VPAD_CHAN_0, patron, (uint8_t)bits);
      sVib.siguiente = ahora + 500;
   }
}

// Lo que pide el juego vibra en el GamePad y en los controles Pro a la vez.
static void vibrar(uint64_t ahora, int jugando)
{
   vibrar_gamepad(ahora, jugando);
   vibrar_pro(sVib.hasta != 0, sVib.fuerza);
}

static void cambiar_idioma(int d)
{
   int i = (idioma_actual() + d + NUM_IDIOMAS) % NUM_IDIOMAS;
   idioma_poner(i);
   ajustes_poner_idioma(i);
   WHBLogPrintf("idioma: %s", idioma_clave(i));
}

static void abrir_opciones(int opcion)
{
   sUi.opciones = 1;
   sUi.opcion = opcion;
   sUi.cerrarHasta = 0;
}

static void cerrar_opciones(void)
{
   sUi.opciones = 0;
   sUi.cerrarHasta = 0;
}

static void cerrar_sesion(void)
{
   sUi.avisoHasta = 0;
   sUi.sel = sUi.fila = 0;
   sUi.busqueda[0] = 0;
   sUi.numVis = 0;
   gfn_cerrar_sesion();
}

static void elegir_opcion(uint64_t ahora)
{
   switch (sUi.opcion) {
   case OPC_IDIOMA:
      cambiar_idioma(1);
      break;
   case OPC_ACTUALIZAR:
      cerrar_opciones();
      gfn_conectar();
      break;
   case OPC_CERRAR:
      if (ahora < sUi.cerrarHasta) {
         cerrar_opciones();
         cerrar_sesion();
      } else {
         sUi.cerrarHasta = ahora + 3000;
         avisar(T("Presiona A otra vez para cerrar la sesión"), 3000);
      }
      break;
   }
}

static void botones_opciones(const VPADStatus *st, int d, uint64_t ahora, int tocado, float tx, float ty)
{
   if (d & DIR_ARRIBA) {
      sUi.opcion = (sUi.opcion + NUM_OPCIONES - 1) % NUM_OPCIONES;
   }
   if (d & DIR_ABAJO) {
      sUi.opcion = (sUi.opcion + 1) % NUM_OPCIONES;
   }
   if (sUi.opcion == OPC_IDIOMA && (d & (DIR_IZQ | DIR_DER))) {
      cambiar_idioma((d & DIR_IZQ) ? -1 : 1);
   }
   if (tocado) {
      for (int i = 0; i < NUM_OPCIONES; i++) {
         float y = OPC_Y + (float)i * OPC_PASO;
         if (tx >= 310 && tx < 970 && ty >= y && ty < y + OPC_ALTO) {
            sUi.opcion = i;
            elegir_opcion(ahora);
            return;
         }
      }
   }
   if (st->trigger & VPAD_BUTTON_A) {
      elegir_opcion(ahora);
   } else if (st->trigger & (VPAD_BUTTON_B | VPAD_BUTTON_PLUS)) {
      cerrar_opciones();
   }
}

static void botones_ficha(const VPADStatus *st, int d, int tocado, float tx, float ty)
{
   const GfnJuego *j = &sInfo.juegos[sUi.vis[sUi.sel]];
   if ((d & DIR_ARRIBA) && j->numVariantes > 1) {
      sUi.fichaVar = (sUi.fichaVar + j->numVariantes - 1) % j->numVariantes;
   }
   if ((d & DIR_ABAJO) && j->numVariantes > 1) {
      sUi.fichaVar = (sUi.fichaVar + 1) % j->numVariantes;
   }
   if (tocado) {
      if (tx < FICHA_X || tx >= FICHA_X + FICHA_W || ty < FICHA_Y || ty >= FICHA_Y + FICHA_H) {
         sUi.ficha = 0; // tocar fuera de la ficha la cierra
         return;
      }
      for (int k = 0; k < j->numVariantes; k++) {
         float y = sUi.fichaTiendasY + (float)k * TIENDA_ALTO;
         if (tx >= FICHA_TEXTO - 10 && tx < FICHA_TEXTO + 610 && ty >= y && ty < y + TIENDA_ALTO) {
            if (k == sUi.fichaVar) {
               jugar();
            } else {
               sUi.fichaVar = k;
            }
            return;
         }
      }
   }
   if (st->trigger & VPAD_BUTTON_A) {
      jugar();
   } else if (st->trigger & (VPAD_BUTTON_B | VPAD_BUTTON_PLUS)) {
      sUi.ficha = 0;
   }
}

static void botones_teclado(const VPADStatus *st, int d, int tocado, float tx, float ty)
{
   if (d & (DIR_ARRIBA | DIR_ABAJO)) {
      sUi.tfila = (sUi.tfila + ((d & DIR_ARRIBA) ? NUM_FILAS_TECLADO - 1 : 1)) % NUM_FILAS_TECLADO;
   }
   if (d & (DIR_IZQ | DIR_DER)) {
      // de tecla en tecla (las anchas ocupan varias columnas), dando la vuelta
      const Tecla *t = tecla_en(sUi.tfila, sUi.tcol);
      sUi.tcol = (d & DIR_DER) ? t->col + t->ancho : t->col - 1;
      sUi.tcol = (sUi.tcol + 10) % 10;
      sUi.tcol = tecla_en(sUi.tfila, sUi.tcol)->col;
   }
   if (tocado) {
      for (int f = 0; f < NUM_FILAS_TECLADO; f++) {
         for (int i = 0; i < FILAS_TECLADO[f].n; i++) {
            const Tecla *k = &FILAS_TECLADO[f].t[i];
            float x, y, w, h;
            tecla_rect(f, k, &x, &y, &w, &h);
            if (tx >= x && tx < x + w && ty >= y && ty < y + h) {
               sUi.tfila = f;
               sUi.tcol = k->col;
               pulsar_tecla(k);
               return;
            }
         }
      }
   }
   if (st->trigger & VPAD_BUTTON_A) {
      pulsar_tecla(tecla_en(sUi.tfila, sUi.tcol));
   } else if (st->trigger & VPAD_BUTTON_B) {
      if (sUi.busqueda[0]) {
         borrar_letra();
      } else {
         sUi.teclado = 0;
      }
   } else if (st->trigger & VPAD_BUTTON_PLUS) {
      sUi.teclado = 0;
   }
   if (!sUi.teclado) {
      // al cerrar: sin espacio al final y la lista desde el principio de los resultados
      size_t l = strlen(sUi.busqueda);
      while (l && sUi.busqueda[l - 1] == ' ') {
         sUi.busqueda[--l] = 0;
      }
      filtrar();
   }
}

static void botones_lista(const VPADStatus *st, int d, int tocado, float tx, float ty)
{
   if (d & DIR_IZQ) {
      mover(-1);
   } else if (d & DIR_DER) {
      mover(1);
   } else if (d & DIR_ARRIBA) {
      mover(-COLUMNAS);
   } else if (d & DIR_ABAJO) {
      mover(COLUMNAS);
   }
   if (tocado) {
      for (int f = 0; f < FILAS; f++) {
         for (int c = 0; c < COLUMNAS; c++) {
            int pos = (sUi.fila + f) * COLUMNAS + c;
            float x = REJILLA_X + (float)c * PASO_X, y = REJILLA_Y + (float)f * PASO_Y;
            if (pos < sUi.numVis && tx >= x && tx < x + CAR_W && ty >= y && ty < y + CAR_H + 30) {
               if (pos == sUi.sel) {
                  abrir_ficha(pos); // tocar la que ya estaba elegida abre su ficha
               } else {
                  sUi.sel = pos;
               }
               return;
            }
         }
      }
   }
   if (st->trigger & VPAD_BUTTON_A) {
      abrir_ficha(sUi.sel);
   } else if (st->trigger & VPAD_BUTTON_Y) {
      sUi.teclado = 1;
      sUi.tfila = 1;
      sUi.tcol = 0;
   } else if ((st->trigger & VPAD_BUTTON_B) && sUi.busqueda[0]) {
      sUi.busqueda[0] = 0;
      filtrar();
   } else if (st->trigger & VPAD_BUTTON_PLUS) {
      abrir_opciones(OPC_IDIOMA);
   }
}

static void botones(void)
{
   // Lo ultimo que llego del GamePad: si en este cuadro no hay muestra nueva se repite (sin pulsaciones nuevas), y
   // si el GamePad no esta (apagado o lejos) queda en cero y se sigue con los controles Pro.
   static VPADStatus gamepad;
   VPADStatus st;
   VPADReadError err = VPAD_READ_SUCCESS;
   if (VPADRead(VPAD_CHAN_0, &st, 1, &err) > 0 && err == VPAD_READ_SUCCESS) {
      gamepad = st;
   } else {
      if (err != VPAD_READ_NO_SAMPLES) {
         memset(&gamepad, 0, sizeof(gamepad));
      }
      st = gamepad;
      st.trigger = st.release = 0;
   }
   mandos_pro_leer();
   juntar_pro(&st);
   uint64_t ahora = gfn_ahora_ms();
   if (sInfo.estado == GFN_JUGANDO) {
      botones_juego(&st, ahora);
      return;
   }
   float tx = 0, ty = 0;
   int tocado = toque(&st, &tx, &ty);
   int d = direcciones(&st, ahora);
   switch (sInfo.estado) {
   case GFN_PREPARANDO:
      if (st.trigger & VPAD_BUTTON_B) {
         WHBLogPrint("cancelado por el usuario");
         gfn_dejar();
      }
      break;
   case GFN_FIN_JUEGO:
      if (st.trigger & VPAD_BUTTON_A) {
         gfn_volver();
      }
      break;
   case GFN_LISTO:
      if (sUi.opciones) {
         botones_opciones(&st, d, ahora, tocado, tx, ty);
      } else if (sUi.teclado) {
         botones_teclado(&st, d, tocado, tx, ty);
      } else if (sUi.ficha) {
         botones_ficha(&st, d, tocado, tx, ty);
      } else {
         botones_lista(&st, d, tocado, tx, ty);
      }
      break;
   case GFN_ERROR:
      if (sUi.opciones) {
         botones_opciones(&st, d, ahora, tocado, tx, ty);
      } else if (st.trigger & VPAD_BUTTON_PLUS) {
         abrir_opciones(OPC_IDIOMA);
      } else if (st.trigger & VPAD_BUTTON_A) {
         gfn_conectar();
      } else if (st.trigger & VPAD_BUTTON_X) {
         if (ahora < sUi.cerrarHasta) {
            sUi.cerrarHasta = 0;
            cerrar_sesion();
         } else {
            sUi.cerrarHasta = ahora + 3000;
            avisar(T("Presiona X otra vez para cerrar la sesión"), 3000);
         }
      }
      break;
   default:
      break;
   }
}

// ---------------------------------------------------------------- registro de la salida

// Al abrir la app se escribe la primera linea de SD:/wiiu/uforce/salida.txt y al cerrarla cada paso (al registro
// UDP y a ese archivo, abriendolo y cerrandolo cada vez para que quede escrito aunque la consola se trabe y haya que
// apagarla a la fuerza). Asi se sabe hasta donde llego el ultimo cierre.
static uint64_t sSalidaDesde; // ms en que empezo el cierre (0 = todavia no)

static void __attribute__((format(printf, 1, 2))) salida(const char *fmt, ...)
{
   char linea[200];
   va_list ap;
   va_start(ap, fmt);
   vsnprintf(linea, sizeof(linea), fmt, ap);
   va_end(ap);
   uint64_t ms = OSTicksToMilliseconds(OSGetTime());
   uint64_t desde = sSalidaDesde ? ms - sSalidaDesde : 0;
   WHBLogPrintf("salida (%u ms): %s", (unsigned)desde, linea);
   FILE *f = fopen(ARCHIVO_SALIDA, "a");
   if (f) {
      if (sSalidaDesde) {
         fprintf(f, "%6u ms  %s\n", (unsigned)desde, linea);
      } else {
         fprintf(f, "           %s\n", linea);
      }
      fclose(f);
   }
}

// El menu HOME deja a la app en segundo plano: el ciclo principal se detiene hasta que vuelva (o se cierre).
// WHBProcIsRunning todavia deja pasar una vuelta del ciclo despues de soltar la pantalla: en esa no se dibuja (sin
// la pantalla, esperar a la GPU podria no terminar nunca, y la orden de cerrar del menu HOME ya no se atenderia).
static volatile int sFrente = 1;

static uint32_t al_fondo(void *ctx)
{
   (void)ctx;
   sFrente = 0;
   vibracion_parar();
   mandos_pro_parar();
   EnMando suelto = {0};
   stream_mando(&suelto); // en el menu HOME no se leen los controles: que el juego no se quede con algo apretado
   raton_soltar_todo();   // un dedo que estaba en la pantalla no hace clic al volver
   salida("menu HOME (segundo plano)");
   return 0;
}

static uint32_t al_frente(void *ctx)
{
   (void)ctx;
   sFrente = 1;
   salida("de vuelta del menu HOME");
   return 0;
}

static void salida_abrir(void)
{
   mkdir("fs:/vol/external01/wiiu", 0777);
   mkdir(CARPETA_APP, 0777);
   FILE *f = fopen(ARCHIVO_SALIDA, "w");
   if (!f) {
      return;
   }
   OSCalendarTime t;
   OSTicksToCalendarTime(OSGetTime(), &t);
   fprintf(f, "UForce %s abierto el %04d-%02d-%02d a las %02d:%02d:%02d\n", VERSION, (int)t.tm_year,
           (int)t.tm_mon + 1, (int)t.tm_mday, (int)t.tm_hour, (int)t.tm_min, (int)t.tm_sec);
   fclose(f);
}

static void salida_empezar(void)
{
   sSalidaDesde = OSTicksToMilliseconds(OSGetTime());
}

// ---------------------------------------------------------------- inicio

// El idioma de la consola (Configuracion de la consola), para la primera vez que se abre la app.
static int idioma_de_la_consola(void)
{
   int r = IDIOMA_ES;
   UCHandle h = UCOpen();
   if (h < 0) {
      return r;
   }
   uint32_t lengua = 0xFFFFFFFF;
   UCSysConfig c;
   memset(&c, 0, sizeof(c));
   snprintf(c.name, sizeof(c.name), "cafe.language");
   c.dataType = UC_DATATYPE_UNSIGNED_INT;
   c.dataSize = sizeof(lengua);
   c.data = &lengua;
   if (UCReadSysConfig(h, 1, &c) == 0) {
      // 1 ingles, 2 frances, 5 espanol, 9 portugues; los demas (japones, aleman, italiano...) en ingles
      r = lengua == 5 ? IDIOMA_ES : lengua == 2 ? IDIOMA_FR : lengua == 9 ? IDIOMA_PT : IDIOMA_EN;
      WHBLogPrintf("idioma de la consola: %u", (unsigned)lengua);
   }
   UCClose(h);
   return r;
}

int main(int argc, char **argv)
{
   (void)argc;
   (void)argv;
   WHBProcInit();
   // Iniciar el sistema de sonido calla el sonido de carga de la Wii U, que si no se repite sin fin.
   AXInitParams audio = {.renderer = AX_INIT_RENDERER_48KHZ, .pipeline = AX_INIT_PIPELINE_SINGLE};
   AXInitWithParams(&audio);
   plat_wiiu_memoria_red(); // antes de abrir sockets
   WHBLogUdpInit();
   WHBLogPrint("UForce " VERSION);
   WHBLogPrintf("memoria de la red: %s", plat_wiiu_memoria_red_estado());
   salida_abrir();
   ProcUIRegisterCallback(PROCUI_CALLBACK_RELEASE, al_fondo, NULL, 100);
   ProcUIRegisterCallback(PROCUI_CALLBACK_ACQUIRE, al_frente, NULL, 100);
   // controles Pro (y el resto de los mandos inalambricos, que no se usan)
   KPADInit();
   WPADEnableURCC(TRUE);

   ajustes_cargar();
   idioma_poner(ajustes_idioma() >= 0 ? ajustes_idioma() : idioma_de_la_consola());
   WHBLogPrintf("idioma: %s", idioma_clave(idioma_actual()));

   char info[160];
   int gpuOk = gpu_iniciar(info, sizeof(info)) == 0;
   WHBLogPrint(info);
   if (gpuOk) {
      texto_iniciar(info, sizeof(info)); // si falla, se ve todo menos las letras
      WHBLogPrint(info);
   }
   sVideo.ok = dec_open(info, sizeof(info)) == 0; // prueba: se vuelve a abrir en cada partida
   WHBLogPrint(info);
   if (sVideo.ok) {
      dec_close();
   }
   red_iniciar();
   stream_iniciar();
   if (gfn_iniciar() != 0) {
      WHBLogPrint("no se pudo crear el hilo de red");
   }
   if (gpuOk && caratulas_iniciar() != 0) {
      WHBLogPrint("no se pudo crear el hilo de las caratulas");
   }
   gfn_conectar();

   int ultimoEstado = -1;
   while (WHBProcIsRunning()) {
      gfn_info(&sInfo);
      if ((int)sInfo.estado != ultimoEstado) {
         if (sInfo.estado == GFN_PREPARANDO && ultimoEstado != GFN_JUGANDO) {
            sVideo.reiniciar = 1; // (abajo, solo con la app al frente)
            sUi.verEstad = 0;
            sUi.finServidorMs = 0;
            sUi.avisosTiempo = 0;
            tj_cerrar();
         }
         if (sInfo.estado == GFN_JUGANDO) {
            sUi.jugandoDesde = gfn_ahora_ms();
            sUi.salirDesde = 0;
         }
         if (sInfo.estado == GFN_LISTO) {
            lista_nueva();
         } else {
            sUi.teclado = sUi.ficha = 0;
            if (sInfo.estado != GFN_ERROR) {
               sUi.opciones = 0;
            }
         }
         ultimoEstado = (int)sInfo.estado;
      }
      int enPartida = sInfo.estado == GFN_PREPARANDO || sInfo.estado == GFN_JUGANDO;
      // las caratulas solo se bajan en la lista (durante la partida la conexion es para el video)
      caratulas_pausar(enPartida);
      if (!sFrente) {
         OSSleepTicks(OSMillisecondsToTicks(16)); // en el menu HOME: nada de pantalla (ver al_fondo)
         continue;
      }
      if (sVideo.reiniciar) {
         sVideo.reiniciar = 0;
         video_reiniciar();
      } else if (dec_abierto() && !enPartida) {
         video_cerrar(); // termino la partida
      }
      botones();
      vibrar(gfn_ahora_ms(), sInfo.estado == GFN_JUGANDO);
      if (enPartida) {
         avisos_tiempo(gfn_ahora_ms());
         decodificar();
      }

      if (!gpuOk) {
         OSSleepTicks(OSMillisecondsToTicks(16));
         continue;
      }
      gpu_cuadro_empezar();
      texto_cuadro();
      caratulas_cuadro();
      for (int drc = 0; drc < 2; drc++) {
         sDrc = drc;
         gpu_pantalla_empezar(drc, FONDO);
         dibujar();
         gpu_pantalla_terminar(drc);
      }
      gpu_cuadro_terminar();
      sUi.cuadro++;
   }

   // Cerrar desde el menu HOME o al apagar: WHBProcIsRunning ya llamo a ProcUIShutdown y la app tiene que terminar
   // sola. Nada aqui puede esperar sin limite (la consola se quedaria en "cargando" para siempre).
   salida_empezar();
   vibracion_parar();
   mandos_pro_parar();
   salida("cerrando (estado %d, memoria de la red %s)", (int)sInfo.estado, plat_wiiu_memoria_red_estado());
   caratulas_avisar_salida(); // que vaya parando mientras se cierra lo de la red
   int redOk = gfn_terminar() == 0; // si se estaba jugando, cierra la sesion en la nube (hasta 3 s)
   salida("%s", redOk ? "hilo de red terminado" : "el hilo de red NO termino");
   int carOk = caratulas_terminar() == 0;
   salida("%s", carOk ? "hilo de caratulas terminado" : "el hilo de caratulas NO termino");
   if (dec_abierto()) {
      if (sFrente) {
         video_cerrar();
         salida("decodificador cerrado");
      } else {
         // se cerro desde el menu HOME en plena partida: en segundo plano el decodificador no responde (asi se
         // trababa GreenU 1.0 al cerrar), asi que no se toca y lo libera el sistema al terminar la app
         salida("decodificador abierto (partida): se deja al sistema");
      }
   } else {
      salida("decodificador ya cerrado");
   }
   if (redOk && carOk) {
      red_terminar(); // con un hilo todavia usandola no se toca
      salida("red cerrada");
   }
   texto_terminar();
   gpu_terminar();
   salida("pantalla cerrada");
   AXQuit();
   salida("WHBProcShutdown");
   WHBLogUdpDeinit();
   WHBProcShutdown();
   salida("fin de main"); // lo que sigue es de la consola (wut y el sistema)
   return 0;
}
