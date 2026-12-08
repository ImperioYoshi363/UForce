# UForce

GeForce NOW en la Wii U: un cliente homebrew (Aroma, .wuhb) que recibe el juego de la nube por WebRTC, decodifica
el H.264 con el decodificador de la consola y lo muestra en la TV y el GamePad. Es el proyecto hermano de
[GreenU](https://github.com/ImperioYoshi363/GreenU) (Xbox Cloud Gaming) y reutilizará su base: WebRTC propio,
decodificación con h264.rpl, dibujo con GX2, audio Opus, interfaz.

UForce es un proyecto no oficial: no está hecho, avalado ni patrocinado por NVIDIA. GeForce NOW es una marca de
NVIDIA. Necesitas tu propia cuenta de GeForce NOW (la gratuita sirve).

## Estado

| Fase | Qué | Estado |
|---|---|---|
| 0 | Herramienta en la PC: capturar el video real de GeForce NOW y probarlo en el reproductor de la consola | lista (8 dic 2026): la Wii U decodifica la captura real a 60 fps, 8.2 ms por cuadro, sin errores |
| 1 | Inicio de sesión con código (y QR) y biblioteca con carátulas en la Wii U | lista (8 dic 2026): en la consola inició sesión con el código, cargó los 26 juegos de la cuenta con sus 26 carátulas y al volver a abrir renovó la sesión sin código |
| 2 | Sesión, fila, anuncios, señalización y WebRTC hasta ver video | pendiente |
| 3 | Controles, audio y vibración | pendiente |
| 4 | Pulido: aviso antes de la hora, reconexión, idiomas | pendiente |

## Lo que manda GeForce NOW (primera captura real, 8 dic 2026)

Cuenta gratuita, servidor en Dallas (zona NP-DAL), Fortnite pedido a 1280x720 y 60 fps:

- Fila de unos 2 minutos; el anuncio se contesta con "no se pudo mostrar" y la sesión sigue.
- Video H.264 High, nivel 3.2, 1280x720, 60.0 fps, 4 cuadros de referencia, sin cuadros B (poc_type 2),
  CABAC, un corte por cuadro. El AUD va al **final** de cada cuadro (no al principio).
- La oferta trae H.264, H.265 y AV1. Pide transport-cc para medir el ancho de banda.
- La cuarta sección de la oferta es audio del cliente al servidor (micrófono). El candidato de medios llega por la
  señalización, no por CloudMatch.
- NVIDIA se quedó en ~1 Mbps (tope pedido: 8 Mbps), con un cuadro clave en promedio cada ~0.6 s. Lo probable es
  que sea porque el cliente de prueba (aiortc) no le devuelve ninguna medida de ancho de banda y pide un cuadro
  clave cada vez que pierde algo. `--remb` prueba si con REMB sube; en la fase 2 el cliente de la consola debe
  contestar con transport-cc o REMB.

## La app (wiiu/uforce, fase 1)

`uforce.wuhb`: inicia sesión con un código en la página de NVIDIA (o escaneando el QR con el celular), guarda la
sesión en la SD y muestra tu biblioteca de GeForce NOW con carátulas, buscador y opciones (idioma, actualizar,
cerrar sesión). A en un juego abre su ficha (tiendas e ID); jugar llega en la fase 2. Funciona con el GamePad y los
controles Pro.

- Compilar: `C:\devkitPro\msys2\usr\bin\bash.exe -lc "make -C /c/wiiu-projects/wup-UForce/wiiu/uforce"`
- Instalar: copiar `wiiu/uforce/uforce.wuhb` a `SD:/wiiu/apps/`.
- En la SD (`SD:/wiiu/uforce/`): `cuenta.json` (la sesión: no la compartas), `ajustes.txt`, `caratulas/` y
  `salida.txt` (los pasos del último cierre).
- Registro: `python tools/udp_log.py` en la PC, en la misma red que la consola.
- Ícono y pantallas de arranque: `python -I tools/arte/hacer_arte.py`.

## Herramientas (tools/)

- `gfn_restest.py`: cliente mínimo para la PC (login, juegos, test, sesiones, analizar). Ver su encabezado.
- `probar_local.py`: prueba de punta a punta contra servidores falsos (`gfn_falso.py`), sin contactar a NVIDIA.
- `pc/`: `gfn.c` y `red.c` de la consola compilados para la PC (`bash tools/pc/build.sh`) y
  `python -I tools/pc/probar_fase1.py`, que los corre contra un NVIDIA falso en 13 casos (código, renovación,
  cerrar sesión, permiso negado, código vencido, `slow_down`, errores, idiomas).
- `udp_log.py`: muestra el registro que manda la consola.
- `arte/hacer_arte.py`: dibuja el ícono y las pantallas de arranque.

## Referencias del protocolo

El código es propio; el protocolo se estudió en:

- [Kasumi](https://github.com/p0mpurin/Kasumi) (GPL-3.0), cliente de GeForce NOW para la New 3DS.
- [OpenNOW-Vita](https://github.com/OpenCloudGaming/OpenNOW-vita) (MPL-2.0), cliente para la PS Vita.
