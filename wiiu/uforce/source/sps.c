#include "sps.h"

#include <string.h>

// Lector de bits sobre la NAL ya sin los bytes de prevencion (00 00 03 -> 00 00).
typedef struct
{
   const uint8_t *d;
   uint32_t n, pos; // en bits
   int malo;
} Bits;

static uint32_t bit(Bits *b)
{
   if (b->pos >= b->n * 8) {
      b->malo = 1;
      return 0;
   }
   uint32_t v = (b->d[b->pos >> 3] >> (7 - (b->pos & 7))) & 1;
   b->pos++;
   return v;
}

static uint32_t bits(Bits *b, int k)
{
   uint32_t v = 0;
   while (k-- > 0) {
      v = (v << 1) | bit(b);
   }
   return v;
}

static uint32_t ue(Bits *b)
{
   int ceros = 0;
   while (!b->malo && bit(b) == 0) {
      if (++ceros > 31) {
         b->malo = 1;
         return 0;
      }
   }
   return ((1u << ceros) - 1) + bits(b, ceros);
}

static int32_t se(Bits *b)
{
   uint32_t k = ue(b);
   return (k & 1) ? (int32_t)((k + 1) / 2) : -(int32_t)(k / 2);
}

static void saltar_lista(Bits *b, int tam)
{
   int ultima = 8, siguiente = 8;
   for (int j = 0; j < tam && !b->malo; j++) {
      if (siguiente != 0) {
         siguiente = (ultima + se(b) + 256) % 256;
      }
      ultima = siguiente == 0 ? ultima : siguiente;
   }
}

static int leer(const uint8_t *rbsp, uint32_t n, SpsInfo *o)
{
   Bits b = {rbsp, n, 8, 0}; // sin el encabezado de la NAL
   o->perfil = (int)bits(&b, 8);
   bits(&b, 8); // banderas de compatibilidad
   o->nivel = (int)bits(&b, 8);
   ue(&b); // seq_parameter_set_id
   uint32_t croma = 1;
   if (o->perfil == 100 || o->perfil == 110 || o->perfil == 122 || o->perfil == 244 || o->perfil == 44
       || o->perfil == 83 || o->perfil == 86 || o->perfil == 118 || o->perfil == 128 || o->perfil == 138
       || o->perfil == 139 || o->perfil == 134 || o->perfil == 135) {
      croma = ue(&b);
      if (croma == 3) {
         bit(&b); // separate_colour_plane_flag
      }
      ue(&b);  // bit_depth_luma_minus8
      ue(&b);  // bit_depth_chroma_minus8
      bit(&b); // qpprime_y_zero_transform_bypass_flag
      if (bit(&b)) { // seq_scaling_matrix_present_flag
         for (int i = 0; i < (croma != 3 ? 8 : 12) && !b.malo; i++) {
            if (bit(&b)) {
               saltar_lista(&b, i < 6 ? 16 : 64);
            }
         }
      }
   }
   ue(&b); // log2_max_frame_num_minus4
   uint32_t poc = ue(&b);
   if (poc == 0) {
      ue(&b);
   } else if (poc == 1) {
      bit(&b);
      se(&b);
      se(&b);
      uint32_t ciclo = ue(&b);
      for (uint32_t i = 0; i < ciclo && i < 256 && !b.malo; i++) {
         se(&b);
      }
   }
   o->refs = (int)ue(&b);
   bit(&b); // gaps_in_frame_num_value_allowed_flag
   uint32_t anchoMb = ue(&b) + 1;
   uint32_t altoMapa = ue(&b) + 1;
   uint32_t soloCuadros = bit(&b);
   if (!soloCuadros) {
      bit(&b); // mb_adaptive_frame_field_flag
   }
   bit(&b); // direct_8x8_inference_flag
   uint32_t cl = 0, cr = 0, ct = 0, cb = 0;
   if (bit(&b)) { // frame_cropping_flag
      cl = ue(&b);
      cr = ue(&b);
      ct = ue(&b);
      cb = ue(&b);
   }
   if (b.malo || anchoMb > 512 || altoMapa > 512) {
      return -1;
   }
   uint32_t ux = croma == 1 || croma == 2 ? 2 : 1;
   uint32_t uy = (croma == 1 ? 2 : 1) * (2 - soloCuadros);
   o->ancho = (int)(anchoMb * 16 - ux * (cl + cr));
   o->alto = (int)(altoMapa * 16 * (2 - soloCuadros) - uy * (ct + cb));
   return 1;
}

int sps_buscar(const uint8_t *au, uint32_t len, SpsInfo *out)
{
   memset(out, 0, sizeof(*out));
   for (uint32_t i = 0; i + 3 < len; i++) {
      if (au[i] != 0 || au[i + 1] != 0 || au[i + 2] != 1) {
         continue;
      }
      uint32_t ini = i + 3;
      if ((au[ini] & 0x1F) != 7) {
         continue;
      }
      // hasta el siguiente codigo de inicio
      uint32_t fin = ini;
      while (fin + 2 < len && !(au[fin] == 0 && au[fin + 1] == 0 && (au[fin + 2] == 1 || au[fin + 2] == 0))) {
         fin++;
      }
      if (fin + 2 >= len) {
         fin = len;
      }
      uint8_t rbsp[SPS_MAX * 2];
      uint32_t n = 0, ceros = 0;
      for (uint32_t k = ini; k < fin && n < sizeof(rbsp); k++) {
         if (ceros >= 2 && au[k] == 3) {
            ceros = 0;
            continue;
         }
         ceros = au[k] == 0 ? ceros + 1 : 0;
         rbsp[n++] = au[k];
      }
      out->largo = (int)(fin - ini < SPS_MAX ? fin - ini : SPS_MAX);
      memcpy(out->bytes, au + ini, (size_t)out->largo);
      return leer(rbsp, n, out);
   }
   return 0;
}

int sps_distinto(const SpsInfo *a, const SpsInfo *b)
{
   return a->largo != b->largo || memcmp(a->bytes, b->bytes, (size_t)a->largo) != 0;
}
