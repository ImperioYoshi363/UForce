// WebSocket de cliente (RFC 6455) para la senalizacion de GeForce NOW (NVST). Nuestro curl se compilo sin
// websockets, asi que curl solo abre la conexion (TCP + TLS, con los certificados de red.c: red_conexion) y aqui
// van el saludo HTTP/1.1 y los cuadros, igual que el WebSocket propio de tools/gfn_restest.py. Un solo hilo a la vez.
#pragma once

typedef struct Ws Ws;

// url: wss://host[:puerto]/ruta?consulta, o ws:// (las pruebas en la PC). cabeceras: "Nombre: valor"..., NULL.
// NULL si fallo; el motivo queda en 'error'.
Ws *ws_abrir(const char *url, const char *const *cabeceras, char *error, int maxError);
// 0 si se mando.
int ws_mandar_texto(Ws *w, const char *texto);
// Espera hasta esperaMs un mensaje completo (contesta los ping solo). 1 = llego: *msg (terminado en 0, vale hasta
// la siguiente llamada), *largo y *binario; 0 = nada todavia; -1 = se cerro o fallo (ws_motivo dice por que).
int ws_recibir(Ws *w, int esperaMs, const char **msg, int *largo, int *binario);
const char *ws_motivo(const Ws *w);
// Manda el cierre (si se puede) y libera todo. Acepta NULL.
void ws_cerrar(Ws *w);
