// Decodificador H.264 por hardware de la Wii U (h264.rpl de wut), como lo usa moonlight-wiiu.
// La salida es NV12: plano Y (1 byte por pixel, "pitch" bytes por renglon) y despues el plano UV
// (U y V intercalados, la mitad de alto).
#pragma once
#include <stdint.h>

typedef struct
{
   const uint8_t *y;
   const uint8_t *uv;
   int32_t width, height, pitch;
   int32_t cropLeft, cropRight, cropTop, cropBottom;
   int32_t matrix; // matrix_coefficients del VUI (1 = BT.709, 5/6 = BT.601), 2 si no viene
   int32_t status;
} FrameNV12;

// Prepara el decodificador. Devuelve 0 si funciono; en *info deja un texto con lo que paso. Si falla no queda
// nada abierto.
int dec_open(char *info, int infoLen);

// Decodifica una unidad de acceso (un cuadro, Annex B). Devuelve el codigo de H264DECExecute.
// En *ticks deja cuanto tardo (en ticks de OSTime). Si salio un cuadro, dec_frame() lo da.
int32_t dec_decode(const uint8_t *au, uint32_t len, double timestamp, uint64_t *ticks);

// Ultimo cuadro que salio del decodificador (NULL si aun no hay ninguno). La CPU puede leerlo.
const FrameNV12 *dec_frame(void);

// Cierra y vuelve a abrir el decodificador sobre la misma memoria, sin soltar los cuadros: el ultimo que salio
// (dec_frame) se sigue pudiendo mostrar. Para cuando el video cambia de parametros (un SPS nuevo) o el decodificador
// se traba. Devuelve 0 si funciono; si no, queda cerrado como con dec_close.
int dec_reiniciar(char *info, int infoLen);

// Cuantos cuadros ha entregado el decodificador desde dec_open().
uint32_t dec_output_count(void);

// 1 entre dec_open (que funciono) y dec_close.
int dec_abierto(void);

// Cierra y libera todo (dec_frame da NULL). Solo con la app al frente: con el menu HOME abierto (segundo plano) las
// funciones del decodificador no vuelven y la consola se queda en "cargando" al cerrar la app.
void dec_close(void);
