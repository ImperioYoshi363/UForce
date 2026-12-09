// El audio del juego: paquetes RTP con Opus (48 kHz, estereo) -> libopus -> un anillo que la plataforma toca en
// bucle (en la consola, dos voces de AX: source/audio_ax.c; en la PC, tools/pc/audio_pc.c, que lo graba).
//
// Todo se llama desde el hilo de la conexion (stream.c): audio_iniciar al empezar, audio_rtp por cada paquete,
// audio_paso en cada vuelta del hilo (cada pocos ms), audio_terminar al final.
#pragma once
#include <stdint.h>

typedef struct
{
   uint32_t paquetes;   // RTP de audio que llegaron
   uint32_t perdidos;   // numeros de secuencia que nunca llegaron
   uint32_t ocultados;  // cuadros que libopus invento para tapar un hueco (PLC)
   uint32_t fec;        // cuadros perdidos rehechos con la copia de baja calidad que trae el siguiente (FEC)
   uint32_t tarde;      // llegaron despues de su turno o repetidos (se tiran)
   uint32_t errores;    // opus_decode fallo
   uint32_t vacios;     // la reproduccion se quedo sin audio y se puso un colchon de silencio
   uint32_t recortesMs; // audio tirado porque el anillo iba demasiado adelantado
   int32_t ajuste;      // muestras quitadas (+) o agregadas (-) para seguir el reloj del servidor
   uint32_t profundidadMs; // audio esperando en el anillo ahora
   uint32_t decodificarUs; // promedio por cuadro desde la llamada anterior
   int activo;          // la plataforma esta tocando
} AudioEstad;

int audio_iniciar(void);                    // 0 si hay decodificador (sin audio no es fatal)
void audio_rtp(const uint8_t *rtp, int n);  // un paquete RTP ya descifrado
void audio_paso(void);                      // sigue a la reproduccion y limpia lo que ya sono
void audio_estad(AudioEstad *e);
void audio_terminar(void);                  // calla y libera (se puede llamar aunque no haya empezado)
