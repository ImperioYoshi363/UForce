// Conexion WebRTC de recepcion (lo que hace RTCPeerConnection en el navegador, solo lo necesario): ICE como agente
// que controla, DTLS-SRTP como cliente, SCTP + DCEP para los canales de datos, y RTCP de receptor (RR, REMB, PLI,
// NACK y, si se negocia, la retroalimentacion transport-cc). Viene de GreenU (xCloud: el cliente hace la oferta,
// pc_oferta); en UForce el servidor de GeForce NOW hace la oferta y el cliente responde (pc_responder).
// No es seguro entre hilos: quien lo use debe llamar todo desde un hilo o con un candado.
#pragma once
#include <stdint.h>

typedef struct Pc Pc;

typedef enum
{
   PC_NUEVA,
   PC_ICE,
   PC_DTLS,
   PC_SCTP,
   PC_LISTA,
   PC_FALLO,
   PC_CERRADA,
} PcEstado;

typedef struct
{
   void (*video)(void *ud, const uint8_t *au, int n, int clave); // unidad de acceso H.264 completa (Annex B)
   void (*audio)(void *ud, const uint8_t *rtp, int n);           // paquete RTP Opus ya descifrado
   void (*mensaje)(void *ud, const char *canal, int texto, const uint8_t *d, int n);
   void (*canales)(void *ud); // los canales de datos quedaron abiertos
   void (*clave)(void *ud);   // se perdio video y se mando un PLI: conviene pedir un IDR tambien por el control
   void *ud;
} PcEventos;

// Tipos de canal de DCEP (RFC 8832)
#define PC_CANAL_CONFIABLE        0x00 // confiable y ordenado
#define PC_CANAL_PARCIAL_TIEMPO_D 0x82 // parcialmente confiable por tiempo, sin orden (param = ms)

typedef struct
{
   const char *etiqueta, *protocolo;
   uint16_t sid;
   uint8_t tipo;   // PC_CANAL_... (0 = confiable y ordenado)
   uint32_t param; // reintentos o milisegundos, segun el tipo
} PcCanal;

typedef struct
{
   uint32_t paqVideo, paqAudio, paqOtros, srtpMalos, srtcpMalos, sr, nacks, plis, stunPeticiones;
   uint32_t reintentos, recuperados, rttMs; // reenvios: NACK repetidos, paquetes que si llegaron, ida y vuelta
   uint32_t relleno;                        // paquetes de video de solo relleno
   uint32_t rtx, rtxRelleno;                // reenvios que llegaron por RTX; de ellos, solo relleno (sondeo)
   uint32_t twcc;                           // retroalimentaciones transport-cc mandadas
   uint64_t bytesVideo;
   uint32_t cuadros, tirados, resincronias, sinLugar, ultimoTam;
} PcEstad;

typedef struct
{
   int kbps; // b=AS del video y lo que pide el REMB
   int twcc; // 1: negociar transport-cc (la medida de ancho de banda del navegador) y mandar su retroalimentacion
} PcOpciones;

extern int pc_prueba_perdida; // % de paquetes RTP que se tiran a proposito (solo para probar los NACK)

Pc *pc_crear(const PcEventos *ev, const PcCanal *canales, int nCanales);
int pc_oferta(Pc *pc, char *sdp, int max);                  // abre el socket, reune candidatos y arma la oferta
// Lo mismo cuando el servidor hace la oferta: abre el socket, reune candidatos, lee la oferta (sus candidatos, si
// trae, quedan como remotos) y arma la respuesta: audio Opus y video H.264 (con RTX) de solo recepcion, canales de
// datos, el audio que el servidor recibiria (microfono) inactivo y lo demas rechazado. Largo de la respuesta o -1.
int pc_responder(Pc *pc, const char *oferta, const PcOpciones *op, char *sdp, int max);
int pc_candidatos(Pc *pc, char (*lineas)[160], int max);    // candidatos locales ("candidate:...")
const char *pc_ufrag(const Pc *pc);
const char *pc_pwd(const Pc *pc);
int pc_respuesta(Pc *pc, const char *sdp);
int pc_candidato(Pc *pc, const char *linea); // candidato remoto (IPv4, o Teredo: se convierte a IPv4)
int pc_num_remotos(const Pc *pc);
void pc_arrancar(Pc *pc);
int pc_paso(Pc *pc, int esperaMs); // recibe, procesa y atiende los tiempos; devuelve el estado
int pc_socket(const Pc *pc);
int pc_enviar(Pc *pc, const char *canal, int texto, const void *d, int n);
int pc_sin_confirmar(const Pc *pc); // lo mandado por los canales de datos que el servidor todavia no confirmo
void pc_pedir_clave(Pc *pc);
// Prueba: durante 'ms' no manda ni recibe nada, como si se cayera el Wi-Fi.
void pc_simular_corte(Pc *pc, uint32_t ms);
void pc_poner_tasa(Pc *pc, uint32_t bps);
void pc_estad(const Pc *pc, PcEstad *e);
PcEstado pc_estado(const Pc *pc);
const char *pc_motivo(const Pc *pc); // por que fallo o se cerro ("" si no)
const char *pc_estado_texto(PcEstado e);
void pc_destruir(Pc *pc);
