// La transmision de un juego de GeForce NOW: la conexion WebRTC (rtc/pc.c) en su propio hilo y una cola de cuadros
// H.264 para el hilo principal. Viene de GreenU (stream.c), sin el protocolo de xCloud: aqui el servidor hace la
// oferta, los candidatos llegan por la senalizacion en cualquier momento y el audio, los controles y la vibracion
// son de la fase 3.
//
// Quien la usa:
//   hilo de red (partida.c): stream_crear (oferta -> respuesta) -> stream_arrancar -> stream_candidato... ->
//                            stream_estado ... -> stream_terminar
//   hilo principal (main.c): stream_tomar_cuadro / stream_soltar_cuadro, stream_pedir_clave
#pragma once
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
