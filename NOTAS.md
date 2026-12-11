# UForce: notas de desarrollo

Cómo se hizo UForce, fase por fase: lo que manda GeForce NOW, lo que se probó en la consola y por qué la app hace
lo que hace. Para instalarla y usarla: [LEEME.md](LEEME.md) (español) o [README.md](README.md) (English).

UForce es el proyecto hermano de [GreenU](https://github.com/ImperioYoshi363/GreenU) (Xbox Cloud Gaming) y usa su
base: WebRTC propio, decodificación con h264.rpl, dibujo con GX2, audio Opus, interfaz.

UForce es un proyecto no oficial: no está hecho, avalado ni patrocinado por NVIDIA. GeForce NOW es una marca de
NVIDIA. Necesitas tu propia cuenta de GeForce NOW (la gratuita sirve).

## Estado

| Fase | Qué | Estado |
|---|---|---|
| 0 | Herramienta en la PC: capturar el video real de GeForce NOW y probarlo en el reproductor de la consola | lista (8 dic 2026): la Wii U decodifica la captura real a 60 fps, 8.2 ms por cuadro, sin errores |
| 1 | Inicio de sesión con código (y QR) y biblioteca con carátulas en la Wii U | lista (8 dic 2026): en la consola inició sesión con el código, cargó los 26 juegos de la cuenta con sus 26 carátulas y al volver a abrir renovó la sesión sin código |
| 2 | Sesión, fila, anuncios, señalización y WebRTC hasta ver video | lista (8 dic 2026): en la consola pasó la fila (del lugar 79, unos 2 min), conectó con el servidor de Texas y mostró Fortnite a 1280x720 y 60 fps, sin paquetes perdidos; al salir con − y + cerró la sesión. En la PC pasa 59/59 contra un NVIDIA falso |
| 3 | Controles, audio, vibración, teclado y ratón | funciona en la consola (8 dic 2026), vibración incluida. En la PC pasa 81/81 contra un NVIDIA falso |
| 4 | Pulido: aviso antes de la hora, cortes de la conexión, idiomas | hecha (9 dic 2026). En la consola (10 dic) funciona el fin de la hora gratis; la reconexión se quitó (NVIDIA cerraba la sesión 3 min después, ver abajo) y ahora la app espera a que el video vuelva solo: un corte de prueba de 10 s y uno real del Wi-Fi de unos 5 s se recuperaron solos y la partida siguió 20 min más. Falta ver en la consola los avisos de 5 min y del último minuto. En la PC pasa 134/134 contra un NVIDIA falso |

UForce 1.0 (10 dic 2026) junta las cuatro fases.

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

## La app (wiiu/uforce)

`uforce.wuhb`: inicia sesión con un código en la página de NVIDIA (o escaneando el QR con el celular), guarda la
sesión en la SD y muestra tu biblioteca de GeForce NOW con carátulas, buscador y opciones (idioma, actualizar,
cerrar sesión). Funciona con el GamePad y los controles Pro.

Jugar: A en un juego abre su ficha; arriba/abajo elige la tienda y A empieza. La app pide un servidor, muestra tu
lugar en la fila (la cuenta gratis tiene fila y un anuncio, que se contesta solo), se conecta y muestra el juego a
1280x720 y 60 fps en la TV y el GamePad, con su sonido. B cancela mientras se prepara; mantener − y + 1.5 s sale
del juego y cierra la sesión en la nube. El botón **Números** (arriba a la derecha del GamePad) muestra los
números de la conexión (fps, Mbps, paquetes, NACK, RTX, transport-cc, el audio, los controles, el teclado y el
ratón).

En el juego, el GamePad y los controles Pro son un solo mando de Xbox, por posición como en GreenU: el botón de
abajo (B) es la A de Xbox, el de la derecha (A) la B, el de la izquierda (Y) la X y el de arriba (X) la Y; L/R son
LB/RB, ZL/ZR los gatillos (todo o nada), + es Menú y − es Vista. Con los controles Pro cuenta la palanca que más se
mueva. Lo que el juego pide vibrar vibra en el GamePad y en los controles Pro (sus motores solo prenden o apagan:
la fuerza se imita prendiéndolos más o menos seguido). El servidor no manda ninguna vibración hasta que el cliente
le dice que su control vibra (un mensaje de 6 bytes por el canal de los controles); la app se lo dice en cuanto el
servidor saluda por ese canal. Probado en la consola con Fortnite.

**El tiempo de la sesión.** La cuenta gratis juega una hora por sesión. Si en la fila hubo anuncio (eso es la cuenta
gratis), la app cuenta la hora desde que GeForce NOW da el servidor y avisa abajo en la pantalla cuando quedan 5
minutos y en el último minuto, con una cuenta regresiva arriba a la derecha. Si GeForce NOW manda su propio aviso
(`timerNotification` por `control_channel`), se muestra en cuanto llega y manda sobre la cuenta propia; si avisa que
no ve actividad, la app pide mover el control. Con el botón **Números** se ve cuánto lleva la sesión y cuánto le
queda. GeForce NOW dice lo que le falta a la sesión en el `SESSION_LENGTH_TIMER` que manda por `control_channel`
(`timerData.beforeEventMS`; en la consola, 3599892 a los 7 s de dar el servidor, con `timerType` DEFAULT): eso manda
sobre la cuenta propia y sirve también para las cuentas de pago, sin anuncios. En la consola (10 dic 2026) GeForce
NOW cerró la sesión gratis a los 60 min 4 s de dar el servidor, con un `exitMessage` y sin ningún
`timerNotification` antes: los avisos de 5 minutos y del último minuto son de la app. Al cerrar
así la app dice que se acabó la hora de la cuenta gratis. Tras un corte del Wi-Fi pide un cuadro clave cada
300 ms hasta que llega (antes cada segundo), para que la imagen vuelva antes.

**Si se cae la conexión.** UForce no reconecta. Si dejan de llegar cuadros, la imagen se queda detenida y a los
3 s la pantalla dice "La conexión se cortó. Esperando a que vuelva...". Mientras la señalización siga abierta,
la app espera hasta 20 s a que el video vuelva solo por la misma conexión (sigue mandando el consentimiento de ICE
cada 2 s y pide un cuadro clave cada 300 ms); si ya se cerró, hasta 12 s. Si no vuelve, o la conexión se cierra
sin que el servidor diga que terminó (BYE, `peerRemoved` o `exitMessage`), la partida termina con "Se perdió la
conexión: ..." y la app cierra la sesión en GeForce NOW. Al terminar o al salir del juego se despide (close en la
señalización, SCTP y DTLS en la de medios).

En la consola (10 dic 2026, 18:47) el corte de prueba de 10 s se recuperó solo: el video volvió al terminar el
corte, el servidor volvió a contestar el consentimiento a los 12 s, NVIDIA no cerró la señalización y la partida
siguió 20 minutos más sin que se cerrara la sesión. A las 19:00 un corte real del Wi-Fi de unos 5 s también se
recuperó solo.

Por qué no reconecta (consola, 10 dic 2026, cinco pruebas con un corte de 20 s): cada vez que la app volvió a
firmar en la señalización, el video volvió en pocos segundos con el juego donde estaba, pero NVIDIA quitó al
jugador de antes y cerró la sesión 180 s después (`exitMessage` con `stopData` 00 00 02 02, distinto del de fin de
la hora, 00 00 02 05). Volver con el mismo nombre y `&reconnect=1` (lo que hace Kasumi desde que vio lo mismo) no
funcionó ninguna de las 4 veces: NVIDIA contestó `peerRemoved` y cerró, o cerró al segundo, se hubiera despedido
la conexión vieja (close 1000) o no, y aunque su señalización siguiera abierta (entonces cerró las dos). La sesión
siguió en el estado 3, sin pausa, hasta el final, así que RESUME no sirve. Sin volver a firmar (16:50) NVIDIA
cerró la señalización él mismo 16 s después de dejar de oír a la consola, y la sesión 180 s después de eso: pasados
unos 16 s la partida ya no tiene arreglo, y reconectar solo daba 3 minutos más que terminaban de golpe.

Toda la app está en español, inglés, portugués y francés (Opciones → Idioma), también los avisos nuevos y los
números de la conexión.

Para las tiendas y los menús de PC (iniciar sesión en Steam, Epic, Ubisoft...), la pantalla del GamePad es un ratón
como el panel de una laptop: el dedo mueve el puntero (no importa dónde se toque), tocar y soltar sin moverlo es el
clic izquierdo y dejar el dedo quieto 0.65 s, el derecho. El botón **Teclado** (arriba a la derecha del GamePad)
abre un teclado de PC de Estados Unidos abajo en las dos pantallas: letras, números, símbolos, Mayúsculas (una vez
o fija), Borrar, Tab, Esc, Enter, flechas, Home, End, Del, PgUp, PgDn, F5 y F11. Se toca o se usa con la cruz y A;
B borra, X es espacio, Y Mayúsculas, + Enter y − lo cierra. Con el teclado abierto los botones no llegan al juego.
Lo que se escribe no queda en el registro (solo cuántas teclas). Epic, Ubisoft y Xbox también se pueden
enlazar a la cuenta de NVIDIA en play.geforcenow.com (Ajustes → Conexiones) para no iniciar sesión en el juego.

Algunos juegos cambian la resolución de la pantalla del servidor al arrancar o al ponerlos en pantalla completa
(Crash Bandicoot lo hace, también en la app oficial de Android), y el servidor manda el video con parámetros nuevos
(el SPS: tamaño, perfil, nivel). El decodificador de la Wii U no sigue con ellos: falla con todos los cuadros y el
video se queda congelado mientras el sonido sigue. Por eso la app revisa el SPS de cada cuadro clave y, si cambió o
si un cuadro clave falla, cierra el decodificador, lo vuelve a abrir y repite ese cuadro (mientras tanto queda en
pantalla el último). Probado en la consola con Crash el 8 dic 2026. El registro anota el SPS de cada partida y cada
reinicio. Si el tamaño nuevo es 1920x1080 se ve, pero la consola decodifica 1080p a unos 50 fps (menos de los 60 que
manda el servidor) y da brincos cada pocos segundos; más grande que eso no se puede decodificar. Si el tamaño no es
16:9 (Crash cambia a 1152x720, que es 16:10), el video se ve con su proporción, centrado y con barras negras, en
lugar de estirado.

- Compilar: `C:\devkitPro\msys2\usr\bin\bash.exe -lc "make -C /c/wiiu-projects/wup-UForce/wiiu/uforce"`
- Instalar: copiar `wiiu/uforce/uforce.wuhb` a `SD:/wiiu/apps/`.
- En la SD (`SD:/wiiu/uforce/`): `cuenta.json` (la sesión: no la compartas), `ajustes.txt`, `caratulas/` y
  `salida.txt` (los pasos del último cierre).
- Para pruebas, a mano en `ajustes.txt`: `kbps=10000` (el tope de video que se le pide a GeForce NOW, de 1000 a
  50000; 10000 si no está), `twcc=0` (medir el ancho de banda solo con REMB, sin transport-cc; `1` si no está) y
  `corte=60` (a los 60 s de video la app deja de mandar y recibir por la red 10 s, como si se cayera el Wi-Fi, para
  ver que el video vuelve solo sin desconectar nada; una vez por cada vez que se abre la app: quítalo después).
- Registro: `python tools/udp_log.py` en la PC, en la misma red que la consola.
- Ícono y pantallas de arranque: `python -I tools/arte/hacer_arte.py`.

## Herramientas (tools/)

- `gfn_restest.py`: cliente mínimo para la PC (login, juegos, test, sesiones, analizar). Ver su encabezado.
- `probar_local.py`: prueba de punta a punta contra servidores falsos (`gfn_falso.py`), sin contactar a NVIDIA.
- `pc/`: el código de la consola compilado para la PC (`bash tools/pc/build.sh`) y dos pruebas contra un NVIDIA
  falso, sin salir de la PC:
  - `python -I tools/pc/probar_fase1.py`: el inicio de sesión y la biblioteca en 13 casos (código, renovación,
    cerrar sesión, permiso negado, código vencido, `slow_down`, errores, idiomas).
  - `python -I tools/pc/probar_fase2.py`: jugar en 7 casos (partida completa, cancelar en la fila, el servidor
    dice BYE, el servidor no manda la oferta, avisos del tiempo y la conexión que se cae a media partida y se
    recupera, el servidor que termina la partida con `exitMessage` y la sesión que ya no existe). El streamer falso (aiortc) manda la captura real de `videos/`,
    pierde el 2 % de los paquetes para que se recuperen por RTX y revisa la retroalimentación transport-cc de la
    app paquete por paquete. También manda sonido (440 Hz a la izquierda y 880 Hz a la derecha, que la app graba
    en un WAV), saluda por `input_channel_v1`, revisa cada estado del control que manda la app, las teclas
    (`Ab@1` y Enter, con Shift) y el ratón (movimientos partidos en pasos de 4096 o menos, en orden con los
    clics), y le manda órdenes de vibración, solo si la app le dijo que el control vibra (como el servidor de
    verdad).
  - `python -I tools/pc/revisar_idiomas.py`: que cada texto que la app traduce (`T(...)` y los pasos de la
    partida) esté en la tabla de `idioma.c` con sus tres traducciones y los mismos `%` que el español.
- `udp_log.py`: muestra el registro que manda la consola.
- `arte/hacer_arte.py`: dibuja el ícono y las pantallas de arranque.

## Referencias del protocolo

El código es propio; el protocolo se estudió en:

- [Kasumi](https://github.com/p0mpurin/Kasumi) (GPL-3.0), cliente de GeForce NOW para la New 3DS: también la
  conexión que se corta (cuándo darla por perdida; su reconexión con RESUME y `&reconnect=1` se probó y se quitó, ver
  "Si se cae la conexión") y el límite de la cuenta gratis.
- [OpenNOW-Vita](https://github.com/OpenCloudGaming/OpenNOW-vita) (MPL-2.0), cliente para la PS Vita.
- [CloudNow](https://github.com/owenselles/CloudNow) (MIT), cliente para Apple TV: el formato de la vibración y el
  aviso que la enciende, y la forma de `timerNotification`.
