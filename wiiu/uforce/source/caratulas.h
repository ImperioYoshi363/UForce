// Caratulas de los juegos: un hilo las baja del catalogo de GeForce NOW (img.nvidiagrid.net), las deja del tamano de la
// lista (imagen.c) y las guarda en SD:/wiiu/uforce/caratulas/ para no volver a bajarlas. La pantalla pide las que
// se ven y las va recibiendo conforme llegan.
#pragma once
#include "gpu.h"

// Despues de red_iniciar() y gpu_iniciar().
int caratulas_iniciar(void);
// Al salir: avisar_salida pide al hilo que pare (sin esperar); terminar espera hasta 3 s y libera todo.
// terminar devuelve -1 si el hilo no termino (entonces no libera nada).
void caratulas_avisar_salida(void);
int caratulas_terminar(void);

// Al empezar cada cuadro de pantalla (antes de dibujar).
void caratulas_cuadro(void);

// La caratula del juego (productId y "Uri" del catalogo) lista para dibujar, o NULL si todavia no esta (queda
// pedida; se baja primero lo que se pidio mas recientemente). Solo desde el hilo principal.
GpuImagen *caratula(const char *productId, const char *uri);

// Sin bajar nada mientras se juega (la conexion es para el video).
void caratulas_pausar(int pausa);
