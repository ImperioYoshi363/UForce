// Idioma de la app: los textos se escriben en espanol en el codigo y T() da la traduccion del idioma elegido
// (tabla en idioma.c; lo que no esta en la tabla sale tal cual).
#pragma once

enum
{
   IDIOMA_ES,
   IDIOMA_EN,
   IDIOMA_PT,
   IDIOMA_FR,
   NUM_IDIOMAS
};

void idioma_poner(int i); // fuera de rango: espanol
int idioma_actual(void);
const char *idioma_nombre(int i); // en su propio idioma: "Español", "English"...
const char *idioma_clave(int i);  // como se guarda en ajustes.txt: "es", "en"...
int idioma_de_clave(const char *clave); // -1 si no se conoce
const char *idioma_locale(void);  // "es-MX", "en-US", "pt-BR", "fr-FR"

// El texto (en espanol, tal como esta en el codigo) en el idioma elegido. Sirve tambien para formatos de printf:
// la traduccion lleva los mismos % en el mismo orden.
const char *T(const char *es) __attribute__((format_arg(1)));
