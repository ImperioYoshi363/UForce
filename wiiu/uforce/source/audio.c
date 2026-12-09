// Ver audio.h. Viene de GreenU tal cual. Parecido al reproductor de green-nx (src/switch/stream/audio_player.cpp),
// pero sobre un anillo que la plataforma toca sola: aqui se escribe por delante de lo que va tocando y se pone en
// ceros lo que ya sono, asi que si un dia se acaba el audio suena silencio y no un pedazo viejo.
#include "audio.h"
#include "audio_plat.h"
#include "rtc/plat.h"

#include <opus/opus.h>
#include <string.h>

#define TASA 48000
#define MS(m) ((m) * (TASA / 1000))
#define ANILLO 16384     // muestras por canal (341 ms)
#define MAX_CUADRO 5760  // 120 ms: lo mas largo que puede ser un cuadro de Opus
#define OBJETIVO_MS 60   // audio que se quiere tener esperando: el colchon contra el jitter de la red
#define BANDA_MS 20      // el servo no hace nada mientras la profundidad este a +-BANDA_MS del objetivo
#define MAXIMO_MS 150    // mas adelantado que esto: se tira el cuadro
#define MINIMO_MS 5      // menos que esto al escribir: se acabo (o casi) y se pone un colchon de silencio
#define MAX_HUECO 5      // paquetes perdidos de un tiron que se tapan; con mas se reinicia el decodificador
#define SIN_SEGUIR_MS 250 // sin seguir la reproduccion tanto tiempo, pudo dar la vuelta al anillo
#define TRAS_VACIO_MS 1000 // despues de quedarse sin audio, el tope es OBJETIVO_MS + BANDA_MS (ver escribir)

static OpusDecoder *sDec;
static int16_t *sIzq, *sDer; // los anillos
static int16_t sPcm[MAX_CUADRO * 2];
static int16_t sCanI[MAX_CUADRO + 1], sCanD[MAX_CUADRO + 1];
static int sActivo, sFallo, sHuboAudio;
static uint64_t sLeido, sEscrito; // muestras por canal desde que empezo a tocar (sLeido % ANILLO = sUltimaPos)
static int sUltimaPos;
static uint64_t sUltimoSeguir, sTrasVacioHasta;
static int sTieneSeq;
static uint16_t sSigSeq;
static int sTamCuadro; // muestras del ultimo cuadro bueno (lo que se inventa para tapar un hueco)
static float sProfMedia;
static uint64_t sUs;
static uint32_t sDecodificados;
static AudioEstad sE;

// n muestras por canal al anillo desde la posicion absoluta pos (i y d en NULL: ceros)
static void poner(uint64_t pos, const int16_t *i, const int16_t *d, int n)
{
   while (n > 0) {
      int k = (int)(pos % ANILLO);
      int t = ANILLO - k < n ? ANILLO - k : n;
      if (i) {
         memcpy(sIzq + k, i, (size_t)t * 2);
         memcpy(sDer + k, d, (size_t)t * 2);
         i += t;
         d += t;
      } else {
         memset(sIzq + k, 0, (size_t)t * 2);
         memset(sDer + k, 0, (size_t)t * 2);
      }
      aplat_escrito(sIzq + k, t * 2);
      aplat_escrito(sDer + k, t * 2);
      pos += (uint64_t)t;
      n -= t;
   }
}

// pregunta por donde va la reproduccion y pone en ceros lo que ya sono
static void seguir(void)
{
   if (!sActivo) {
      return;
   }
   int pos = aplat_posicion();
   if (pos < 0) {
      return;
   }
   uint64_t ahora = plat_ms();
   int d = (pos - sUltimaPos + ANILLO) % ANILLO;
   if (ahora - sUltimoSeguir > SIN_SEGUIR_MS) {
      // no se sabe cuantas vueltas dio: todo a ceros y la siguiente escritura vuelve a juntar colchon
      poner(0, NULL, NULL, ANILLO);
      sLeido += (uint64_t)d;
      sEscrito = sLeido;
   } else if (d) {
      poner(sLeido, NULL, NULL, d);
      sLeido += (uint64_t)d;
   }
   sUltimaPos = pos;
   sUltimoSeguir = ahora;
}

// n muestras estereo intercaladas al anillo
static void escribir(const int16_t *pcm, int n)
{
   if (sFallo || n <= 0) {
      return;
   }
   if (!sActivo) {
      if (aplat_abrir(sIzq, sDer, ANILLO) != 0) {
         sFallo = 1;
         plat_log("audio: la plataforma no pudo tocar el audio");
         return;
      }
      sActivo = 1;
      sLeido = sEscrito = 0;
      sUltimaPos = 0;
      sUltimoSeguir = plat_ms();
   }
   seguir();
   int64_t prof = (int64_t)(sEscrito - sLeido);
   if (prof < MS(MINIMO_MS)) {
      // se acabo el audio (o empieza): lo que hay de aqui a OBJETIVO_MS ya esta en ceros y sirve de colchon
      if (sHuboAudio) {
         sE.vacios++;
         sTrasVacioHasta = plat_ms() + TRAS_VACIO_MS;
      }
      sEscrito = sLeido + MS(OBJETIVO_MS);
      prof = MS(OBJETIVO_MS);
      sProfMedia = OBJETIVO_MS;
   }
   // Si se acabo porque la red se atoro, lo que se junto llega de golpe en cuanto se destapa. El hueco ya se oyo:
   // de esa rafaga solo se toca lo que cabe en el colchon normal, y lo demas (audio viejo) se tira, para que el
   // sonido no quede atrasado respecto al video, que tambien se pone al dia.
   int tope = plat_ms() < sTrasVacioHasta ? OBJETIVO_MS + BANDA_MS : MAXIMO_MS;
   if (prof + n > MS(tope)) {
      sE.recortesMs += (uint32_t)(n / MS(1));
      return;
   }
   sHuboAudio = 1;
   // Servo: el reloj de 48 kHz del servidor y el de la consola no son iguales; sin esto el anillo se vaciaria o
   // se llenaria poco a poco. Si la profundidad media se sale de la banda, el cuadro se acorta o alarga (repartido
   // en todo el cuadro con interpolacion). Por arriba se acorta mas mientras mas lejos este, hasta 1/120 del cuadro
   // (8 de 960 muestras, 0.8 %: el tono casi no cambia): despues de un atoron del Wi-Fi llega una rafaga de audio
   // que lo deja atrasado respecto al video, y asi se pone al dia en segundos en vez de minutos.
   sProfMedia += ((float)prof / (float)MS(1) - sProfMedia) * 0.02f;
   int m = n;
   float exceso = sProfMedia - (float)OBJETIVO_MS;
   if (n > 32 && exceso > BANDA_MS) {
      int k = 1 + (int)((exceso - (float)BANDA_MS) / 10.0f);
      int tope = n / 120 > 1 ? n / 120 : 1;
      k = k > tope ? tope : k;
      m = n - k;
      sE.ajuste += k;
   } else if (n > 32 && exceso < -BANDA_MS) {
      m = n + 1;
      sE.ajuste--;
   }
   if (m == n) {
      for (int j = 0; j < n; j++) {
         sCanI[j] = pcm[2 * j];
         sCanD[j] = pcm[2 * j + 1];
      }
   } else {
      // interpolacion lineal: la primera y la ultima muestra se quedan donde estan (sin saltos entre cuadros)
      for (int j = 0; j < m; j++) {
         uint32_t p = (uint32_t)((((uint64_t)j * (uint64_t)(n - 1)) << 16) / (uint64_t)(m - 1));
         int k = (int)(p >> 16);
         int f = (int)(p & 0xFFFF) >> 1; // 15 bits: diferencia (17 bits con signo) * f cabe en un int
         int k2 = k + 1 < n ? k + 1 : k;
         sCanI[j] = (int16_t)(pcm[2 * k] + (((pcm[2 * k2] - pcm[2 * k]) * f) >> 15));
         sCanD[j] = (int16_t)(pcm[2 * k + 1] + (((pcm[2 * k2 + 1] - pcm[2 * k + 1]) * f) >> 15));
      }
   }
   poner(sEscrito, sCanI, sCanD, m);
   sEscrito += (uint64_t)m;
}

// c NULL: inventar un cuadro (PLC). fec: rehacer el cuadro perdido con la copia que trae el paquete c.
static void decodificar(const uint8_t *c, int n, int fec)
{
   uint64_t t0 = plat_us();
   int r = opus_decode(sDec, c, n, sPcm, c && !fec ? MAX_CUADRO : sTamCuadro, fec);
   sUs += plat_us() - t0;
   sDecodificados++;
   if (r < 0) {
      if (sE.errores++ < 3) {
         plat_log("audio: opus_decode fallo (%d) con %d bytes", r, n);
      }
      return;
   }
   if (!c) {
      sE.ocultados++;
   } else if (fec) {
      sE.fec++;
   } else {
      sTamCuadro = r;
   }
   escribir(sPcm, r);
}

int audio_iniciar(void)
{
   audio_terminar();
   memset(&sE, 0, sizeof(sE));
   sActivo = sFallo = sHuboAudio = 0;
   sTieneSeq = 0;
   sTrasVacioHasta = 0;
   sTamCuadro = MS(20);
   sUs = 0;
   sDecodificados = 0;
   int err = 0;
   sDec = opus_decoder_create(TASA, 2, &err);
   sIzq = aplat_memoria(ANILLO * 2);
   sDer = aplat_memoria(ANILLO * 2);
   if (!sDec || !sIzq || !sDer) {
      plat_log("audio: no se pudo preparar (opus %d)", err);
      audio_terminar();
      return -1;
   }
   return 0;
}

static int carga_rtp(const uint8_t *d, int n, uint16_t *seq, const uint8_t **carga)
{
   if (n < 12 || (d[0] >> 6) != 2) {
      return -1;
   }
   int h = 12 + (d[0] & 0x0F) * 4;
   if (d[0] & 0x10) { // extension de cabecera
      if (n < h + 4) {
         return -1;
      }
      h += 4 + ((d[h + 2] << 8) | d[h + 3]) * 4;
   }
   int fin = n;
   if (d[0] & 0x20) { // relleno
      fin -= d[n - 1];
   }
   if (fin < h) {
      return -1;
   }
   *seq = (uint16_t)((d[2] << 8) | d[3]);
   *carga = d + h;
   return fin - h;
}

void audio_rtp(const uint8_t *rtp, int n)
{
   uint16_t seq;
   const uint8_t *c;
   int m;
   if (!sDec || (m = carga_rtp(rtp, n, &seq, &c)) < 0) {
      return;
   }
   if (sE.paquetes++ == 0) {
      plat_log("audio: primer paquete (%d bytes de Opus)", m);
   }
   if (sTieneSeq) {
      int16_t dif = (int16_t)(seq - sSigSeq);
      if (dif < 0) {
         sE.tarde++; // ya se tapo su hueco
         return;
      }
      if (dif > 0) {
         sE.perdidos += (uint32_t)dif;
         if (dif <= MAX_HUECO && m > 0) {
            for (int i = 0; i < dif - 1; i++) {
               decodificar(NULL, 0, 0);
            }
            decodificar(c, m, 1);
         } else {
            opus_decoder_ctl(sDec, OPUS_RESET_STATE);
         }
      }
   }
   sTieneSeq = 1;
   sSigSeq = (uint16_t)(seq + 1);
   if (m > 0) {
      decodificar(c, m, 0);
   }
}

void audio_paso(void)
{
   seguir();
}

void audio_estad(AudioEstad *e)
{
   *e = sE;
   e->activo = sActivo;
   int64_t prof = (int64_t)(sEscrito - sLeido);
   e->profundidadMs = sActivo && prof > 0 ? (uint32_t)(prof / MS(1)) : 0;
   e->decodificarUs = sDecodificados ? (uint32_t)(sUs / sDecodificados) : 0;
   sUs = 0;
   sDecodificados = 0;
}

void audio_terminar(void)
{
   if (sActivo) {
      aplat_cerrar();
      sActivo = 0;
   }
   if (sDec && sE.paquetes) {
      plat_log("audio: fin: %u paquetes, %u perdidos (%u inventados, %u con FEC), %u tarde, %u errores, %u veces sin "
               "audio, %u ms recortados, ajuste de reloj %d",
               (unsigned)sE.paquetes, (unsigned)sE.perdidos, (unsigned)sE.ocultados, (unsigned)sE.fec,
               (unsigned)sE.tarde, (unsigned)sE.errores, (unsigned)sE.vacios, (unsigned)sE.recortesMs, (int)sE.ajuste);
   }
   if (sDec) {
      opus_decoder_destroy(sDec);
      sDec = NULL;
   }
   aplat_liberar(sIzq);
   aplat_liberar(sDer);
   sIzq = sDer = NULL;
}
