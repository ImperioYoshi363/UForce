// Lectura y escritura de enteros en orden de red (big-endian) y little-endian, byte por byte, para que el mismo
// codigo sirva en la Wii U (big-endian) y en la PC (little-endian) sin depender de la alineacion.
#pragma once
#include <stdint.h>

static inline uint16_t rd16(const uint8_t *p)
{
   return (uint16_t)((p[0] << 8) | p[1]);
}

static inline uint32_t rd32(const uint8_t *p)
{
   return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static inline void wr16(uint8_t *p, uint16_t v)
{
   p[0] = (uint8_t)(v >> 8);
   p[1] = (uint8_t)v;
}

static inline void wr32(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)(v >> 24);
   p[1] = (uint8_t)(v >> 16);
   p[2] = (uint8_t)(v >> 8);
   p[3] = (uint8_t)v;
}

static inline void wr16le(uint8_t *p, uint16_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
}

static inline void wr32le(uint8_t *p, uint32_t v)
{
   p[0] = (uint8_t)v;
   p[1] = (uint8_t)(v >> 8);
   p[2] = (uint8_t)(v >> 16);
   p[3] = (uint8_t)(v >> 24);
}

static inline uint16_t rd16le(const uint8_t *p)
{
   return (uint16_t)(p[0] | (p[1] << 8));
}

static inline uint32_t rd32le(const uint8_t *p)
{
   return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// double IEEE 754 en little-endian (el protocolo de entrada de xCloud lo usa para el tiempo)
static inline void wrdouble_le(uint8_t *p, double d)
{
   union {
      double d;
      uint64_t u;
   } c;
   c.d = d;
   for (int i = 0; i < 8; i++) {
      p[i] = (uint8_t)(c.u >> (8 * i));
   }
}
