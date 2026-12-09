// Donde dibujar un video sin deformarlo. Solo calcula (sin GX2), para poder probarlo en la PC.
#pragma once

// Un video de vw x vh pixeles (ya sin el recorte) en una pantalla de pw x ph: lo mas grande que quepa con su
// proporcion, centrado. Lo que sobra a los lados (o arriba y abajo) queda para barras negras. Si la barra seria de
// menos de 4 pixeles, llena la pantalla (1366x768, por ejemplo, casi es 16:9). Las medidas salen en pixeles enteros.
static inline void encuadrar(int vw, int vh, float pw, float ph, float *x, float *y, float *w, float *h)
{
   *x = 0.0f;
   *y = 0.0f;
   *w = pw;
   *h = ph;
   if (vw <= 0 || vh <= 0) {
      return;
   }
   float ex = pw / (float)vw, ey = ph / (float)vh;
   float escala = ex < ey ? ex : ey;
   float ancho = (float)(int)((float)vw * escala + 0.5f);
   float alto = (float)(int)((float)vh * escala + 0.5f);
   if (pw - ancho >= 4.0f) {
      *w = ancho;
      *x = (float)(int)((pw - ancho) / 2.0f);
   }
   if (ph - alto >= 4.0f) {
      *h = alto;
      *y = (float)(int)((ph - alto) / 2.0f);
   }
}
