# UForce 1.0

GeForce NOW en la Wii U: app homebrew para Aroma (.wuhb) que juega tus juegos de GeForce NOW con el GamePad (o un
control Pro de Wii U), en la TV y en la pantalla del GamePad a la vez. Video 720p a 60 fps, sonido, vibración,
ratón táctil y teclado de PC en pantalla, biblioteca con carátulas, buscador y cuatro idiomas (español, inglés,
portugués y francés).

*English: [README.md](README.md)*

El instalable está en [Releases](../../releases).

Se necesita una Wii U con Aroma y una cuenta de GeForce NOW. La gratuita sirve: hay fila (con un anuncio, que la app
se salta sola) y cada sesión dura hasta una hora. Las cuentas de pago deberían funcionar, pero no se han probado.
UForce muestra tu biblioteca de GeForce NOW: los juegos que agregaste en play.geforcenow.com o en la app de
GeForce NOW.

## Instalar y usar

1. Copiar `uforce.wuhb` a `SD:/wiiu/apps/` y abrirlo desde el menú de la Wii U.
2. La primera vez pide iniciar sesión: escanear el QR con el celular, o abrir la página que muestra en el celular o
   la computadora y escribir el código.
3. Recomendado: salida de TV de la consola a 720p (Configuración de la consola > TV), porque el juego llega en 720p.

Controles en la lista (GamePad o control Pro, con los mismos botones):

| Botón | Qué hace |
| --- | --- |
| Cruz / palanca, o tocar | elegir juego (tocar otra vez la carátula elegida lo abre) |
| A | abrir el juego: arriba/abajo elige la tienda y A lo juega |
| Y | buscar (teclado en pantalla) |
| B | quitar la búsqueda; en un juego, volver |
| + | Opciones: idioma, actualizar la lista, cerrar sesión |

Mientras la app prepara el servidor (fila, anuncio), B cancela.

Jugando, el GamePad y los controles Pro son un solo control de Xbox por posición: el botón de abajo (B) es la A de
Xbox, el de la derecha (A) la B, el de la izquierda (Y) la X y el de arriba (X) la Y; L/R son LB/RB, ZL/ZR los
gatillos, + es Menú y − es Vista. Mantener **− y + 1.5 s** para salir del juego (también cierra la sesión en la
nube).

En la pantalla del GamePad:

- El dedo mueve el puntero del ratón, como el panel de una laptop (no importa dónde se toque). Tocar y soltar es
  el clic izquierdo; dejar el dedo quieto un momento, el derecho.
- **Teclado** (arriba a la derecha) abre un teclado de PC de Estados Unidos en las dos pantallas: se toca o se usa
  con la cruz y A. B borra, X es espacio, Y Mayúsculas, + Enter y − lo cierra. Con el teclado abierto los botones
  no llegan al juego.
- **Números** (arriba a la derecha) muestra los números de la conexión: fps, Mbps, paquetes perdidos, sonido,
  tiempo de la sesión.

Bueno saber:

- 720p es lo más que la consola hace a 60 fps. Algunos juegos cambian la resolución de la pantalla del servidor
  (Crash Bandicoot al ponerse en pantalla completa): UForce la sigue, con barras negras si no es 16:9. Más de
  1920x1080 la consola no lo puede decodificar y 1080p va a unos 50 fps: pon esos juegos a 1280x720.
- Con la cuenta gratis la app avisa cuando quedan 5 minutos y cuenta el último minuto. Al acabarse la hora,
  GeForce NOW cierra la sesión.
- La Wii U solo tiene Wi-Fi de 2.4 GHz, así que puede haber congelados cortos. Si la imagen se detiene 3 s, la
  pantalla lo dice y la app espera hasta 20 s a que vuelva sola; si no vuelve, termina la partida y cierra la
  sesión. UForce no reconecta: GeForce NOW cerró la sesión 3 minutos después de cada reconexión que probamos
  (detalles en [NOTAS.md](NOTAS.md)).
- Epic, Ubisoft y Xbox se pueden enlazar a tu cuenta de NVIDIA en play.geforcenow.com (Ajustes > Conexiones) para
  que los juegos no pidan iniciar sesión.

En la SD (`SD:/wiiu/uforce/`) quedan la sesión (`cuenta.json`, **privado**: quien lo tenga puede usar la cuenta;
Opciones > Cerrar sesión lo borra), los ajustes (`ajustes.txt`: idioma), el caché de carátulas (`caratulas/`) y
`salida.txt`, los pasos de la última vez que se cerró la app (si la consola se traba al cerrar, ahí se ve dónde).
El registro se ve en la PC con `python tools/udp_log.py`.

## Compilar

Con devkitPro (wiiu-dev, ppc-libopus, ppc-freetype, ppc-libpng, ppc-bzip2, ppc-brotli, ppc-zlib):

    make -C wiiu/uforce

UForce usa su propia mbedTLS 2.28.8 (con DTLS-SRTP) y curl 8.7.1 compiladas contra ella; ya compiladas están en
`wiiu/libs/wiiu` (y `wiiu/libs/pc` para las pruebas en la PC). Para rehacerlas: descomprimir mbedtls-2.28.8 en
`wiiu/libs/src/` (y en `wiiu/libs/src-pc/` para la PC), aplicar `wiiu/libs/parches/mbedtls-2.28.8-wiiu.patch` (o
`-pc.patch`) con `git apply -p1` desde esa carpeta y correr `wiiu/libs/build_wiiu.sh`.

El icono y las pantallas de arranque (`wiiu/uforce/meta/`) se dibujan con `python -I tools/arte/hacer_arte.py`.

## Partes

- `wiiu/uforce/source/`: la app. `gfn.c` (inicio de sesión y biblioteca), `partida.c` (la sesión en la nube: fila,
  anuncios, señalización), `ws.c` (WebSocket), `rtc/` (WebRTC propio: STUN, DTLS-SRTP, SCTP, jitter con NACK y
  transport-cc), `stream.c` (video, controles y mensajes del servidor), `entrada.c` (mensajes del control, teclado,
  ratón y vibración), `decodificador.c` / `sps.c` (H.264), `audio.c` (Opus), `gpu.c` / `texto.c` (GX2 y la fuente
  del sistema), `caratulas.c` / `imagen.c` (carátulas), `teclado_juego.c` (el teclado de PC), `idioma.c`
  (traducciones), `main.c` (pantallas y botones).
- `tools/pc/`: el código de la consola compilado en la PC (`build.sh`) y sus pruebas contra un GeForce NOW falso,
  sin contactar a NVIDIA: `probar_fase1.py` (inicio de sesión y biblioteca), `probar_fase2.py` (jugar: video,
  sonido, controles, vibración, avisos del tiempo, cortes de la conexión) y `revisar_idiomas.py` (traducciones).
- `tools/gfn_restest.py`: un cliente mínimo de GeForce NOW para la PC, en Python (necesita la cuenta).
- [NOTAS.md](NOTAS.md): cómo se hizo, fase por fase, y lo que se aprendió del protocolo.

Los comentarios del código están en español.

## Gracias

A [Kasumi](https://github.com/p0mpurin/Kasumi) (New 3DS) y [OpenNOW-Vita](https://github.com/OpenCloudGaming/OpenNOW-vita)
(PS Vita), clientes de GeForce NOW cuyo protocolo sigue UForce; a [CloudNow](https://github.com/owenselles/CloudNow)
(Apple TV), por los mensajes de vibración; a [moonlight-wiiu](https://github.com/GaryOderNichts/moonlight-wiiu),
cuyo shader de video usa UForce; y a [GreenU](https://github.com/ImperioYoshi363/GreenU), su hermano para Xbox
Cloud Gaming. El código de UForce es propio.

## Licencia

GPL-3.0 o posterior ([LICENSE](LICENSE)). El shader de video viene de moonlight-wiiu (GPL-3.0), así que quien
comparta UForce, modificado o no, tiene que compartir también su código con la misma licencia. Lo demás que va
dentro (stb_image, el generador de QR de Nayuki, Mbed TLS, curl, FreeType, Opus, zlib, Brotli, libpng, bzip2, wut)
tiene licencias libres compatibles; la lista y los textos están en [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)
y en [licenses/](licenses/).

UForce es un proyecto no oficial y sin fines de lucro, sin garantía. No está afiliado con NVIDIA ni con Nintendo,
ni lo respaldan. NVIDIA y GeForce NOW son marcas de NVIDIA; Wii U es marca de Nintendo.
