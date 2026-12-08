// Lo que el usuario elige y se recuerda entre una vez y otra: SD:/wiiu/uforce/ajustes.txt, una linea
// "clave=valor" por ajuste (se puede editar a mano; lo que no se entiende se ignora).
//   idioma=es|en|pt|fr   (se elige en Opciones)
//   kbps=10000           tope del video que se le pide a GeForce NOW (solo a mano, para pruebas)
//   twcc=1|0             1: medir el ancho de banda con transport-cc como el navegador; 0: solo REMB (a mano)
#pragma once

// Lee el archivo. Si no existe o no dice el idioma, ajustes_idioma() da -1.
void ajustes_cargar(void);

// IDIOMA_... de idioma.h, o -1 si nunca se eligio.
int ajustes_idioma(void);
// Lo cambia y guarda el archivo. 0 si se pudo guardar.
int ajustes_poner_idioma(int i);

// kbps= y twcc= del archivo, o 'siFalta' si no estan.
int ajustes_kbps(int siFalta);
int ajustes_twcc(int siFalta);
