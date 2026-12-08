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
| 2 | Sesión, fila, anuncios, señalización y WebRTC hasta ver video | lista (8 dic 2026): en la consola pasó la fila (del lugar 79, unos 2 min), conectó con el servidor de Texas y mostró Fortnite a 1280x720 y 60 fps, sin paquetes perdidos; al salir con − y + cerró la sesión. En la PC pasa 59/59 contra un NVIDIA falso |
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
  clave cada vez que pierde algo. `--remb` prueba si con REMB sube. La app de la consola (fase 2) contesta con
  las dos cosas: transport-cc cada 50 ms y REMB cada segundo con el tope pedido.

## La primera partida en la consola (UForce 0.2, 8 dic 2026)

Cuenta gratuita, zona NP-DAL-04 (Texas), Fortnite:

- Fila de unos 2 minutos, del lugar 79 al 13 (el lugar sube y baja), luego unos 10 s de preparación.
- La señalización va por wss al nombre del servidor con guiones (el certificado se verifica). La oferta no trae
  candidatos: llegan tres por la señalización (srflx, puerto 5004); la consola se quedó con el segundo.
- ICE, DTLS y SCTP en 1.4 s; el primer cuadro llegó 2.5 s después de la respuesta. Video estable a 60 fps,
  sin paquetes perdidos, 0 NACK, 0 congelados.
- Con un solo pedido de cuadro clave (el del inicio), NVIDIA no repite cuadros clave: con la pantalla quieta de
  Fortnite el video bajó a ~58 kbps. El ~1 Mbps de la fase 0 eran sobre todo los cuadros clave que pedía aiortc. Si
  el tope sube con movimiento se verá en la fase 3, ya con controles.
- El servidor abre `control_channel` y `remote_trace_channel`. Por `control_channel` llegan muchos
  `NvExtendedCommandMessage` y un `SESSION_LENGTH_TIMER` (para el aviso de la hora, fase 4); por
  `input_channel_v1` llegan 4 bytes (`0e 02 03 00`, el saludo de los controles, fase 3).

## La app (wiiu/uforce, fase 2)

`uforce.wuhb`: inicia sesión con un código en la página de NVIDIA (o escaneando el QR con el celular), guarda la
sesión en la SD y muestra tu biblioteca de GeForce NOW con carátulas, buscador y opciones (idioma, actualizar,
cerrar sesión). Funciona con el GamePad y los controles Pro.

Jugar (fase 2, solo video): A en un juego abre su ficha; arriba/abajo elige la tienda y A empieza. La app pide un
servidor, muestra tu lugar en la fila (la cuenta gratis tiene fila y un anuncio, que se contesta solo), se conecta
y muestra el juego a 1280x720 y 60 fps en la TV y el GamePad. B cancela mientras se prepara; mantener − y +
1.5 s sale del juego y cierra la sesión en la nube. Tocar la pantalla del GamePad muestra los números de la
conexión (fps, Mbps, paquetes, NACK, RTX, transport-cc). El sonido y los controles dentro del juego llegan en la
fase 3.

- Compilar: `C:\devkitPro\msys2\usr\bin\bash.exe -lc "make -C /c/wiiu-projects/wup-UForce/wiiu/uforce"`
- Instalar: copiar `wiiu/uforce/uforce.wuhb` a `SD:/wiiu/apps/`.
- En la SD (`SD:/wiiu/uforce/`): `cuenta.json` (la sesión: no la compartas), `ajustes.txt`, `caratulas/` y
  `salida.txt` (los pasos del último cierre).
- Para pruebas, a mano en `ajustes.txt`: `kbps=10000` (el tope de video que se le pide a GeForce NOW, de 1000 a
  50000; 10000 si no está) y `twcc=0` (medir el ancho de banda solo con REMB, sin transport-cc; `1` si no está).
- Registro: `python tools/udp_log.py` en la PC, en la misma red que la consola.
- Ícono y pantallas de arranque: `python -I tools/arte/hacer_arte.py`.

## Herramientas (tools/)

- `gfn_restest.py`: cliente mínimo para la PC (login, juegos, test, sesiones, analizar). Ver su encabezado.
- `probar_local.py`: prueba de punta a punta contra servidores falsos (`gfn_falso.py`), sin contactar a NVIDIA.
- `pc/`: el código de la consola compilado para la PC (`bash tools/pc/build.sh`) y dos pruebas contra un NVIDIA
  falso, sin salir de la PC:
  - `python -I tools/pc/probar_fase1.py`: el inicio de sesión y la biblioteca en 13 casos (código, renovación,
    cerrar sesión, permiso negado, código vencido, `slow_down`, errores, idiomas).
  - `python -I tools/pc/probar_fase2.py`: jugar en 4 casos (partida completa, cancelar en la fila, el servidor
    dice BYE, el servidor no manda la oferta). El streamer falso (aiortc) manda la captura real de `videos/`,
    pierde el 2 % de los paquetes para que se recuperen por RTX y revisa la retroalimentación transport-cc de la
    app paquete por paquete.
- `udp_log.py`: muestra el registro que manda la consola.
- `arte/hacer_arte.py`: dibuja el ícono y las pantallas de arranque.

## Referencias del protocolo

El código es propio; el protocolo se estudió en:

- [Kasumi](https://github.com/p0mpurin/Kasumi) (GPL-3.0), cliente de GeForce NOW para la New 3DS.
- [OpenNOW-Vita](https://github.com/OpenCloudGaming/OpenNOW-vita) (MPL-2.0), cliente para la PS Vita.
