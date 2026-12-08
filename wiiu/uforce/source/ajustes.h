// Lo que el usuario elige y se recuerda entre una vez y otra: SD:/wiiu/uforce/ajustes.txt, una linea
// "clave=valor" por ajuste (se puede editar a mano; lo que no se entiende se ignora).
#pragma once

// Lee el archivo. Si no existe o no dice el idioma, ajustes_idioma() da -1.
void ajustes_cargar(void);

// IDIOMA_... de idioma.h, o -1 si nunca se eligio.
int ajustes_idioma(void);
// Lo cambia y guarda el archivo. 0 si se pudo guardar.
int ajustes_poner_idioma(int i);
