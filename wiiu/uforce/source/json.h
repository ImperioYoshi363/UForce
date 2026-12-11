// Lector de JSON pequeno (sin dependencias): arma un arbol de nodos y deja buscar campos.
// Lo usan las respuestas de Microsoft / Xbox. Los textos quedan en UTF-8 (se decodifican los \uXXXX).
#pragma once
#include <stddef.h>

typedef enum
{
   JSON_NULO,
   JSON_BOOL,
   JSON_NUMERO,
   JSON_TEXTO,
   JSON_LISTA,
   JSON_OBJETO,
} JsonTipo;

typedef struct Json
{
   JsonTipo tipo;
   char *clave;       // nombre del campo si esta dentro de un objeto
   char *texto;       // JSON_TEXTO
   double numero;     // JSON_NUMERO; JSON_BOOL: 0 o 1
   struct Json *hijo; // primer elemento de una lista u objeto
   struct Json *sig;  // siguiente elemento
} Json;

// Lee un texto terminado en 0. Devuelve NULL si no es JSON valido.
Json *json_leer(const char *texto);
void json_liberar(Json *j);

// Campo de un objeto (NULL si no es objeto o no existe).
Json *json_campo(const Json *obj, const char *clave);
// Campos anidados separados por punto: "offeringSettings.regions".
Json *json_ruta(const Json *j, const char *ruta);
// Texto de un campo (NULL si falta o no es texto).
const char *json_texto(const Json *obj, const char *clave);
double json_numero(const Json *obj, const char *clave, double siFalta);
// 1 si el campo es true.
int json_verdad(const Json *obj, const char *clave);
int json_cuantos(const Json *lista);
Json *json_elemento(const Json *lista, int i);

// Escribe s como cadena JSON (con comillas) en dst, hasta n bytes y siempre terminada en 0.
// Devuelve el largo completo que necesita (sin el 0), como snprintf.
size_t json_escapar(char *dst, size_t n, const char *s);

// Una linea para el registro con lo sencillo de o: "ruta=valor" de cada numero, si/no, null y texto corto (hasta
// 24 letras), entrando en los objetos, en el primer elemento de las listas de objetos y en los textos que son JSON,
// hasta 4 niveles ("timerData.remainingSec=300"). De los textos largos solo el largo y de las listas cuantos
// tienen. Las claves de 'saltar' (separadas por comas; NULL = ninguna) no se miran. Siempre termina en 0; devuelve
// el largo que hubiera necesitado, como snprintf.
size_t json_resumen(const Json *o, const char *saltar, char *d, size_t n);
