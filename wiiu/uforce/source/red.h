// Peticiones HTTPS con curl + mbedTLS, verificando los certificados de los servidores (certificados.h).
// Cada hilo usa su propio canal: RED_PRINCIPAL el hilo de gfn.c, RED_IMAGENES el de las caratulas.
// (Igual que en GreenU, sin lo propio de Xbox.)
#pragma once
#include <stddef.h>

typedef struct
{
   long estado;      // codigo HTTP; 0 si no hubo respuesta (ver 'error')
   char *cuerpo;     // respuesta terminada en 0 (NULL si vino vacia)
   size_t largo;
   char error[160];  // por que fallo la conexion (si estado == 0)
   int relojMal;     // 1: la fecha de la consola esta atrasada; 2: adelantada (los certificados no cuadran)
} RedRespuesta;

enum
{
   RED_PRINCIPAL,
   RED_IMAGENES,
   RED_CANALES
};

// Fecha y hora de la consola, en el idioma de la app ("6 de diciembre de 2026, 16:12").
void red_fecha_consola(char *d, int n);

// Una vez, desde el hilo principal.
int red_iniciar(void);
void red_terminar(void);

// Hace fallar enseguida las peticiones en curso y las siguientes (para salir de la app).
void red_cancelar(void);

// metodo: "GET", "POST", "PUT" o "DELETE". cuerpo puede ser NULL. tipo: el Content-Type del cuerpo.
// cabeceras: lista de "Nombre: valor" terminada en NULL (o NULL). Una "User-Agent: ..." reemplaza la de siempre.
// Devuelve 0 si llego una respuesta HTTP (de cualquier codigo) y -1 si no.
int red_pedir(const char *metodo, const char *url, const char *cuerpo, const char *tipo,
              const char *const *cabeceras, RedRespuesta *r);
// Igual, por el canal 'canal' (RED_...), para pedir desde otro hilo.
int red_pedir_en(int canal, const char *metodo, const char *url, const char *cuerpo, const char *tipo,
                 const char *const *cabeceras, RedRespuesta *r);
void red_liberar(RedRespuesta *r);

// Arma "k1=v1&k2=v2" (application/x-www-form-urlencoded) de una lista "k1", "v1", ..., NULL. Liberar con free().
char *red_formulario(const char *const *pares);
