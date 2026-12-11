// Cuenta de GeForce NOW: inicio de sesion con codigo (login.nvidia.com, RFC 8628, como OpenNOW-Vita y Kasumi), la
// credencial larga guardada en la SD, el servidor que le toca a la cuenta (vpcId) y la biblioteca de juegos con sus
// caratulas (games.geforce.com/graphql). Mismo protocolo que tools/gfn_restest.py. Todo corre en un hilo propio; la
// pantalla lee una copia del estado con gfn_info(). Jugar (la sesion en CloudMatch, la fila y la conexion) esta en
// partida.c, que corre en el mismo hilo.
#pragma once
#include <stdint.h>

typedef enum
{
   GFN_TRABAJANDO, // conectando: ver 'paso'
   GFN_CODIGO,     // esperando que el usuario escriba el codigo en la pagina
   GFN_LISTO,      // sesion iniciada y biblioteca cargada
   GFN_ERROR,
   GFN_PREPARANDO, // pidiendo un servidor, en la fila o conectando el video de 'juego': ver 'paso' y 'fila'
   GFN_JUGANDO,    // llega el video (stream.h)
   GFN_FIN_JUEGO,  // la partida termino o no se pudo empezar: 'error' y 'detalle' (vacios si la cerro el usuario)
} GfnEstado;

#define GFN_MAX_JUEGOS  300
#define GFN_MAX_TIENDAS 4

typedef struct
{
   char id[16];     // el numero del juego en esa tienda (appId para CloudMatch, fase 2)
   char tienda[24]; // "STEAM", "EPIC"... tal como lo da NVIDIA
   int jugado;      // la cuenta ya lo jugo desde esa tienda (tiene lastPlayedDate)
} GfnVariante;

typedef struct
{
   char nombre[96];
   char imagen[200];  // caratula en img.nvidiagrid.net ("" si no hay)
   int numVariantes;
   GfnVariante var[GFN_MAX_TIENDAS];
   int elegida;       // la variante para jugar: la ultima jugada, si no la primera
} GfnJuego;

typedef struct
{
   uint32_t version;  // cambia cada vez que cambia algo
   GfnEstado estado;
   char paso[96];     // que esta haciendo (GFN_TRABAJANDO)
   char codigo[24];   // GFN_CODIGO: el codigo a escribir
   char pagina[96];   // GFN_CODIGO: donde escribirlo, sin "https://"
   char enlace[320];  // GFN_CODIGO: la pagina con el codigo ya puesto (para el QR); "" si NVIDIA no la manda
   uint64_t venceMs;  // GFN_CODIGO: cuando vence (mismo reloj que gfn_ahora_ms)
   char error[128];   // GFN_ERROR: que fallo
   char detalle[320]; // GFN_ERROR: detalle tecnico
   char cuenta[64];   // nombre de la cuenta para el encabezado ("" si no se sabe)
   char servidor[32]; // vpcId: la zona de servidores de la cuenta ("NP-DAL-06")
   // la partida (GFN_PREPARANDO / GFN_JUGANDO / GFN_FIN_JUEGO)
   char juego[96];    // el nombre del juego
   int fila;          // GFN_PREPARANDO: lugar en la fila (0 = no hay fila)
   char lugarJuego[64]; // donde quedo el servidor ("NP-DAL-05, Dallas"; "" hasta saberlo)
   uint64_t sesionDesdeMs; // cuando GeForce NOW dio el servidor (gfn_ahora_ms; 0 = todavia no): de aqui corre el
                           // tiempo de la sesion
   int limiteS;            // lo que dura la sesion, si se sabe (cuenta gratis: 3600); 0 = no se sabe
   int numJuegos;
   GfnJuego juegos[GFN_MAX_JUEGOS];
} GfnInfo;

// Crea el hilo de red. Llamar despues de red_iniciar().
int gfn_iniciar(void);
// Inicia sesion (con la credencial guardada en la SD o pidiendo codigo) y carga la biblioteca. Tambien sirve para
// volver a leer la lista.
void gfn_conectar(void);
// Borra la sesion guardada y vuelve a pedir codigo.
void gfn_cerrar_sesion(void);
// Copia el estado actual a *info si cambio desde la ultima vez (compara info->version).
void gfn_info(GfnInfo *info);
// Empieza a jugar la variante 'variante' (su tienda) del juego 'indice' de la lista (GFN_LISTO -> GFN_PREPARANDO ->
// GFN_JUGANDO).
void gfn_jugar(int indice, int variante);
// Deja de jugar (o cancela mientras se prepara): cierra la sesion en la nube y vuelve a GFN_LISTO.
void gfn_dejar(void);
// En GFN_FIN_JUEGO: volver a la lista.
void gfn_volver(void);
// Detiene el hilo (para salir de la app): si se esta jugando, espera hasta 3 s a que se cierre la sesion en la nube;
// al hilo, hasta 5 s. -1 si el hilo no termino.
int gfn_terminar(void);

uint64_t gfn_ahora_ms(void);

// Nombre de una tienda para la pantalla ("EPIC" -> "Epic Games Store"); la misma clave si no se conoce.
const char *gfn_nombre_tienda(const char *clave);

#ifdef GFN_PRUEBA_PC
// Solo para la prueba en la PC (tools/pc): servidores falsos y carpeta de la sesion.
void gfn_prueba_urls(const char *login, const char *cloudmatch, const char *graphql, const char *carpeta);
#endif
