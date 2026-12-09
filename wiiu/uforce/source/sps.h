// El SPS de H.264 (los parametros del video: perfil, nivel, tamano, cuadros de referencia) dentro de una unidad de
// acceso Annex B. Solo leer bytes, para que se pueda probar en la PC.
#pragma once
#include <stdint.h>

#define SPS_MAX 96 // bytes del SPS que se guardan para compararlo con el siguiente

typedef struct
{
   int perfil, nivel;   // profile_idc y level_idc (32 = 3.2)
   int ancho, alto;     // ya con el recorte
   int refs;            // max_num_ref_frames
   uint8_t bytes[SPS_MAX];
   int largo;           // bytes guardados del SPS (desde el encabezado de la NAL; si es mas largo, los primeros)
} SpsInfo;

// Busca el SPS (NAL tipo 7) en au. 1 si lo encontro y lo pudo leer, 0 si no hay, -1 si estaba mal armado.
int sps_buscar(const uint8_t *au, uint32_t len, SpsInfo *out);
// 1 si los dos SPS son distintos.
int sps_distinto(const SpsInfo *a, const SpsInfo *b);
