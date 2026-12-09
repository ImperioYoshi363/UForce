#include "teclado_juego.h"

#include "entrada.h"
#include "gpu.h"
#include "idioma.h"
#include "stream.h"
#include "texto.h"

#include <vpad/input.h>

#include <stdio.h>
#include <string.h>

// los colores de main.c
#define PANEL  0x1A1F29
#define PANEL2 0x272E3C
#define ACENTO 0x4DA3FF
#define BLANCO 0xF2F5F7
#define GRIS   0x95A3AB

#define COLUMNAS 11
#define FILAS 5
#define TECLA_W 104.0f
#define TECLA_H 62.0f
#define AIRE 8.0f
#define X0 28.0f                              // (1280 - (11 x 104 + 10 x 8)) / 2
#define Y0 (720.0f - 12.0f - FILAS * (TECLA_H + AIRE) + AIRE)
#define BRILLO_MS 150                          // la tecla pulsada se ve encendida un momento

enum
{
   TK_CAR,    // un caracter (txt[0]); con Mayusculas, la letra en mayuscula
   TK_ESP,    // una tecla de PC (vk y scancode)
   TK_MAYUS,  // Mayusculas: una vez, fija, apagada
   TK_PAGINA, // letras <-> simbolos
   TK_CERRAR,
};

typedef struct
{
   const char *txt; // lo que dice (con tr, pasa por T())
   uint8_t col, ancho, tipo, tr;
   uint16_t vk, scan;
} Tk;

typedef struct
{
   const Tk *t;
   int n;
} Fila;

#define CAR(s, c) {s, c, 1, TK_CAR, 0, 0, 0}
#define ESP(s, c, w, vk, sc) {s, c, w, TK_ESP, 0, vk, sc}
#define BORRAR {"Borrar", 10, 1, TK_ESP, 1, 0x08, 0x0E}

static const Tk ABC0[] = {CAR("1", 0), CAR("2", 1), CAR("3", 2), CAR("4", 3), CAR("5", 4), CAR("6", 5),
                          CAR("7", 6), CAR("8", 7), CAR("9", 8), CAR("0", 9), BORRAR};
static const Tk ABC1[] = {CAR("q", 0), CAR("w", 1), CAR("e", 2), CAR("r", 3), CAR("t", 4), CAR("y", 5),
                          CAR("u", 6), CAR("i", 7), CAR("o", 8), CAR("p", 9), CAR("-", 10)};
static const Tk ABC2[] = {CAR("a", 0), CAR("s", 1), CAR("d", 2), CAR("f", 3), CAR("g", 4), CAR("h", 5),
                          CAR("j", 6), CAR("k", 7), CAR("l", 8), CAR("@", 9), CAR(".", 10)};
static const Tk ABC3[] = {{"Mayús", 0, 2, TK_MAYUS, 1, 0, 0}, CAR("z", 2), CAR("x", 3), CAR("c", 4), CAR("v", 5),
                          CAR("b", 6), CAR("n", 7), CAR("m", 8), CAR("_", 9), CAR(",", 10)};
static const Tk SIM0[] = {CAR("!", 0), CAR("@", 1), CAR("#", 2), CAR("$", 3), CAR("%", 4), CAR("^", 5),
                          CAR("&", 6), CAR("*", 7), CAR("(", 8), CAR(")", 9), BORRAR};
static const Tk SIM1[] = {CAR("~", 0), CAR("`", 1), CAR("+", 2), CAR("=", 3), CAR("[", 4), CAR("]", 5),
                          CAR("{", 6), CAR("}", 7), CAR("\\", 8), CAR("|", 9), CAR(":", 10)};
static const Tk SIM2[] = {CAR(";", 0), CAR("'", 1), CAR("\"", 2), CAR("<", 3), CAR(">", 4), CAR("/", 5),
                          CAR("?", 6), CAR(",", 7), CAR(".", 8), CAR("-", 9), CAR("_", 10)};
// las flechas: su texto se elige al dibujar (la fuente puede no tenerlas)
static const Tk SIM3[] = {ESP("", 0, 1, 0x25, 0x4B),     ESP("", 1, 1, 0x26, 0x48),     ESP("", 2, 1, 0x28, 0x50),
                          ESP("", 3, 1, 0x27, 0x4D),     ESP("Home", 4, 1, 0x24, 0x47), ESP("End", 5, 1, 0x23, 0x4F),
                          ESP("Del", 6, 1, 0x2E, 0x53),  ESP("PgUp", 7, 1, 0x21, 0x49), ESP("PgDn", 8, 1, 0x22, 0x51),
                          ESP("F5", 9, 1, 0x74, 0x3F),   ESP("F11", 10, 1, 0x7A, 0x57)};
static const Tk ABAJO[] = {{"", 0, 2, TK_PAGINA, 0, 0, 0},           ESP("Tab", 2, 1, 0x09, 0x0F),
                           {"Espacio", 3, 4, TK_ESP, 1, 0x20, 0x39}, ESP("Esc", 7, 1, 0x1B, 0x01),
                           ESP("Enter", 8, 2, 0x0D, 0x1C),           {"Cerrar", 10, 1, TK_CERRAR, 1, 0, 0}};

#define N(a) ((int)(sizeof(a) / sizeof((a)[0])))
static const Fila PAGINAS[2][FILAS] = {
   {{ABC0, N(ABC0)}, {ABC1, N(ABC1)}, {ABC2, N(ABC2)}, {ABC3, N(ABC3)}, {ABAJO, N(ABAJO)}},
   {{SIM0, N(SIM0)}, {SIM1, N(SIM1)}, {SIM2, N(SIM2)}, {SIM3, N(SIM3)}, {ABAJO, N(ABAJO)}},
};

static struct
{
   int abierto, pagina;
   int mayus;           // 0 no, 1 la siguiente letra, 2 fija
   int fila, col;       // la tecla elegida con la cruz
   const Tk *brilla;    // la ultima pulsada
   uint64_t brillaHasta;
} s;

static const Tk *tecla_en(int fila, int col)
{
   const Fila *f = &PAGINAS[s.pagina][fila];
   for (int i = 0; i < f->n; i++) {
      if (col >= f->t[i].col && col < f->t[i].col + f->t[i].ancho) {
         return &f->t[i];
      }
   }
   return &f->t[f->n - 1];
}

static void rect(int fila, const Tk *k, float *x, float *y, float *w, float *h)
{
   *x = X0 + (float)k->col * (TECLA_W + AIRE);
   *y = Y0 + (float)fila * (TECLA_H + AIRE);
   *w = (float)k->ancho * TECLA_W + (float)(k->ancho - 1) * AIRE;
   *h = TECLA_H;
}

static const char *etiqueta(const Tk *k, char *tmp)
{
   static const char *FLECHAS[4] = {"←", "↑", "↓", "→"}, *SIN[4] = {"<", "^", "v", ">"};
   static const uint32_t CP[4] = {0x2190, 0x2191, 0x2193, 0x2192};
   static const uint16_t VK[4] = {0x25, 0x26, 0x28, 0x27};
   if (k->tipo == TK_PAGINA) {
      return s.pagina ? "abc" : "?123";
   }
   for (int i = 0; i < 4; i++) {
      if (k->tipo == TK_ESP && k->vk == VK[i] && !k->txt[0]) {
         return texto_tiene(CP[i]) ? FLECHAS[i] : SIN[i];
      }
   }
   if (k->tipo == TK_CAR && s.mayus && k->txt[0] >= 'a' && k->txt[0] <= 'z') {
      tmp[0] = (char)(k->txt[0] - 'a' + 'A');
      tmp[1] = 0;
      return tmp;
   }
   return k->tr ? T(k->txt) : k->txt;
}

static void pulsar(const Tk *k, uint64_t ahora)
{
   s.brilla = k;
   s.brillaHasta = ahora + BRILLO_MS;
   switch (k->tipo) {
   case TK_CAR: {
      char c = k->txt[0];
      int letra = c >= 'a' && c <= 'z';
      if (letra && s.mayus) {
         c = (char)(c - 'a' + 'A');
      }
      uint16_t vk, scan, mods;
      if (en_tecla_de(c, &vk, &scan, &mods)) {
         stream_tecla(vk, scan, mods);
      }
      if (letra && s.mayus == 1) {
         s.mayus = 0;
      }
      break;
   }
   case TK_ESP:
      stream_tecla(k->vk, k->scan, 0);
      break;
   case TK_MAYUS:
      s.mayus = (s.mayus + 1) % 3;
      break;
   case TK_PAGINA:
      s.pagina = !s.pagina;
      s.col = tecla_en(s.fila, s.col)->col;
      break;
   case TK_CERRAR:
      s.abierto = 0;
      break;
   }
}

void tj_abrir(void)
{
   s.abierto = 1;
   s.mayus = 0;
   s.brilla = NULL;
}

void tj_cerrar(void)
{
   s.abierto = 0;
}

int tj_abierto(void)
{
   return s.abierto;
}

void tj_botones(uint32_t apretados, int arriba, int abajo, int izq, int der, uint64_t ahora)
{
   if (apretados & VPAD_BUTTON_MINUS) {
      s.abierto = 0;
      return;
   }
   if (arriba || abajo) {
      s.fila = (s.fila + (arriba ? FILAS - 1 : 1)) % FILAS;
   }
   if (izq || der) {
      const Tk *t = tecla_en(s.fila, s.col);
      int c = der ? t->col + t->ancho : t->col - 1;
      s.col = tecla_en(s.fila, (c + COLUMNAS) % COLUMNAS)->col;
   }
   if (apretados & VPAD_BUTTON_A) {
      pulsar(tecla_en(s.fila, s.col), ahora);
   } else if (apretados & VPAD_BUTTON_B) {
      stream_tecla(0x08, 0x0E, 0); // Borrar
   } else if (apretados & VPAD_BUTTON_X) {
      stream_tecla(0x20, 0x39, 0); // espacio
   } else if (apretados & VPAD_BUTTON_Y) {
      s.mayus = (s.mayus + 1) % 3;
   } else if (apretados & VPAD_BUTTON_PLUS) {
      stream_tecla(0x0D, 0x1C, 0); // Enter
   }
}

int tj_tocar(float x, float y, uint64_t ahora)
{
   if (!s.abierto || y < TJ_ARRIBA) {
      return 0;
   }
   for (int f = 0; f < FILAS; f++) {
      const Fila *fi = &PAGINAS[s.pagina][f];
      for (int i = 0; i < fi->n; i++) {
         float kx, ky, kw, kh;
         rect(f, &fi->t[i], &kx, &ky, &kw, &kh);
         if (x >= kx && x < kx + kw && y >= ky && y < ky + kh) {
            s.fila = f;
            s.col = fi->t[i].col;
            pulsar(&fi->t[i], ahora);
            return 1;
         }
      }
   }
   return 1;
}

void tj_dibujar(uint64_t ahora)
{
   if (!s.abierto) {
      return;
   }
   gpu_rect(0, TJ_ARRIBA, GPU_ANCHO, GPU_ALTO - TJ_ARRIBA, PANEL, 0.92f);
   char tmp[2];
   for (int f = 0; f < FILAS; f++) {
      const Fila *fi = &PAGINAS[s.pagina][f];
      for (int i = 0; i < fi->n; i++) {
         const Tk *k = &fi->t[i];
         float x, y, w, h;
         rect(f, k, &x, &y, &w, &h);
         int elegida = f == s.fila && k == tecla_en(s.fila, s.col);
         int brilla = k == s.brilla && ahora < s.brillaHasta;
         int prendida = k->tipo == TK_MAYUS && s.mayus;
         uint32_t fondo = brilla || (k->tipo == TK_MAYUS && s.mayus == 2) ? ACENTO : PANEL2;
         gpu_rect(x, y, w, h, fondo, 1.0f);
         if (elegida) { // marco de la tecla elegida con la cruz
            gpu_rect(x, y, w, 4, ACENTO, 1.0f);
            gpu_rect(x, y + h - 4, w, 4, ACENTO, 1.0f);
            gpu_rect(x, y, 4, h, ACENTO, 1.0f);
            gpu_rect(x + w - 4, y, 4, h, ACENTO, 1.0f);
         }
         const char *e = etiqueta(k, tmp);
         float tam = k->tipo == TK_CAR || (k->tipo == TK_ESP && !k->txt[0]) ? 30.0f : 21.0f;
         if (texto_ancho(tam, e) > w - 10) {
            tam = 17.0f;
         }
         texto_centrado(x + w * 0.5f, y + (h - texto_alto_linea(tam)) * 0.5f, tam,
                        prendida && s.mayus == 1 ? ACENTO : BLANCO, e);
      }
   }
   texto_centrado(GPU_ANCHO * 0.5f, TJ_ARRIBA + 12, 20, GRIS,
                  T("Teclado: B borra · X espacio · Y mayúsculas · + Enter · - cierra"));
}
