// La transmision de un juego de GeForce NOW: la conexion WebRTC (rtc/pc.c) en su propio hilo, una cola de cuadros
// H.264 para el hilo principal, el sonido (audio.c) y el control, el teclado, el raton y la vibracion por
// input_channel_v1 (entrada.c).
// Viene de GreenU (stream.c), sin el protocolo de xCloud: aqui el servidor hace la oferta y los candidatos llegan por
// la senalizacion en cualquier momento.
//
// Quien la usa:
//   hilo de red (partida.c): stream_crear (oferta -> respuesta) -> stream_arrancar -> stream_candidato... ->
//                            stream_estado / stream_salud ... -> stream_terminar
//   hilo principal (main.c): stream_tomar_cuadro / stream_soltar_cuadro, stream_pedir_clave, stream_mando,
//                            stream_tecla, stream_raton_..., stream_tomar_vibracion, stream_tomar_aviso_tiempo
// El audio lo toca el mismo hilo de la conexion.
#pragma once
#include "audio.h"
#include "entrada.h"
#include "rtc/pc.h"

#include <stdint.h>

typedef enum
{
   ST_NADA,       // no hay transmision
   ST_CONECTANDO, // ICE / DTLS / canales / esperando el primer cuadro
   ST_JUGANDO,    // ya llego video
   ST_TERMINO,    // fallo o el servidor la cerro (ver el motivo)
} StEstado;

// Una vez, al empezar la app (antes de que cualquier hilo use lo demas).
void stream_iniciar(void);

// ---- hilo de red
// Abre la conexion (socket, STUN) y arma la respuesta SDP a la oferta del servidor. 0 si funciono.
int stream_crear(const char *oferta, const PcOpciones *op, char *respuesta, int max);
int stream_candidatos(char (*lineas)[160], int max); // los propios ("candidate:...")
const char *stream_ufrag(void);
const char *stream_pwd(void);
// Un candidato remoto ("candidate:..."); se puede llamar antes y despues de stream_arrancar (se encola).
void stream_candidato(const char *linea);
int stream_arrancar(void);  // empieza el hilo de la conexion
void stream_terminar(void); // detiene el hilo y libera todo (se puede llamar aunque no haya empezado)

// ---- cualquier hilo
StEstado stream_estado(char *motivo, int max);
// Estadisticas de la conexion y de la cola de cuadros.
void stream_estad(PcEstad *e, uint32_t *encolados, uint32_t *desbordes);

typedef struct
{
   AudioEstad audio;     // del ultimo segundo
   int version;          // del protocolo de los controles (0 = el servidor todavia no saludo)
   uint32_t informes;    // estados del control mandados
   uint32_t saltados;    // no mandados porque lo anterior seguia sin confirmar
   uint32_t vibraciones; // ordenes de vibracion que llegaron
   uint32_t teclas, clics, movimientos; // del teclado en pantalla y del raton (la pantalla tactil)
   uint32_t eventosPerdidos;            // teclas o clics que no cupieron en la cola
} StEstadExtra;
void stream_estad_extra(StEstadExtra *e);

// Para decidir si la conexion se perdio (partida.c espera a que vuelva) o si el servidor termino la partida a
// proposito.
typedef struct
{
   uint32_t sinVideoMs; // desde el ultimo cuadro que llego (o desde stream_crear, si todavia ninguno)
   int finServidor;     // llego exitMessage por control_channel: se cerro el juego, se acabo el tiempo...
} StSalud;
void stream_salud(StSalud *s);

// ---- hilo principal
typedef struct
{
   const uint8_t *datos; // unidad de acceso H.264 (Annex B)
   int largo;
   int clave; // trae un IDR
} StCuadro;

// Siguiente cuadro de la cola (1 si habia). Sus datos valen hasta stream_soltar_cuadro().
int stream_tomar_cuadro(StCuadro *c);
void stream_soltar_cuadro(void);
// El decodificador fallo: pedir un cuadro clave (y no entregar nada hasta que llegue).
void stream_pedir_clave(void);
// Estado del control (se manda en cuanto cambia y cada 16 ms aunque no cambie).
void stream_mando(const EnMando *m);
// Una tecla (apretar y soltar), con su codigo virtual de Windows, su scancode y los modificadores (EN_MOD_...).
void stream_tecla(uint16_t vk, uint16_t scan, uint16_t mods);
// El raton: mover (relativo, en pixeles de la imagen; se suma hasta que sale) y apretar o soltar un boton
// (EN_RATON_...). Todo sale en el orden en que se pidio.
void stream_raton_mover(int dx, int dy);
void stream_raton_boton(int boton, int abajo);

typedef struct
{
   uint16_t fuerte, debil; // motores grande y chico del mando de Xbox, 0..65535 (vibran hasta la siguiente orden)
} StVibracion;
// La ultima orden de vibracion del juego; 1 si llego una nueva desde la vez anterior.
int stream_tomar_vibracion(StVibracion *v);

// Un aviso del tiempo de GeForce NOW (timerNotification por control_channel): 1 si llego uno desde la vez
// anterior, con su codigo (1 o 2: se acerca el limite de la sesion; 4: sin actividad; 6: el limite maximo) y los
// segundos que quedan (-1 si no vinieron).
int stream_tomar_aviso_tiempo(int *codigo, int *segundos);
// Lo que le falta a la sesion segun GeForce NOW (beforeEventMS de SESSION_LENGTH_TIMER, al llegar): 1 si llego uno
// desde la vez anterior.
int stream_tomar_falta(uint32_t *ms);
