# UForce

GeForce NOW on the Wii U. UForce is a homebrew app for [Aroma](https://aroma.foryour.cafe) that plays your
GeForce NOW games on the TV and the Wii U GamePad at the same time, with the GamePad or a Wii U Pro Controller as
an Xbox controller.

*Español: [LEEME.md](LEEME.md)*

- 720p at 60 fps, decoded by the console's own H.264 decoder
- Sound and rumble
- The GamePad's touch screen works as a mouse, and an on-screen PC keyboard, for store sign-ins and PC menus
  (Steam, Epic, Ubisoft...)
- Your GeForce NOW library as a grid of box covers, with a search and touch screen support
- English, Español, Português and Français (it starts in the console's language)
- Sign in with a code or a QR code on your phone or computer: no password typed on the console

## What you need

- A Wii U with Aroma
- A GeForce NOW account. The free one works: you wait in a queue (with an ad, which UForce skips on its own) and
  each session lasts up to an hour. Paid memberships should work too, but have not been tested.
- Games in your GeForce NOW library: UForce shows the games you added on play.geforcenow.com or in the GeForce
  NOW app.

## Install

1. Download `uforce.wuhb` from [Releases](../../releases) and copy it to `SD:/wiiu/apps/` on the SD card.
2. Open UForce from the Wii U Menu.
3. The first time, scan the QR code with your phone, or open the page it shows on your phone or computer and type
   the code.
4. Recommended: set the console's TV output to 720p (System Settings > TV), since the game arrives in 720p.

## Controls

In the game list (GamePad or Pro Controller, same buttons):

| Button | Does |
| --- | --- |
| D-pad / stick, or touch | choose a game (touch the chosen cover again to open it) |
| A | open the game: up/down picks the store, A plays |
| Y | search (on-screen keyboard) |
| B | clear the search; on a game, go back |
| + | Options: language, refresh the list, sign out |

While UForce gets a server ready (queue, ad), B cancels.

While playing, the GamePad and the Pro Controllers are one Xbox controller, by position: the bottom button (Wii U
B) is Xbox A, the right one (A) is B, the left one (Y) is X and the top one (X) is Y; L/R are LB/RB, ZL/ZR the
triggers, + is Menu and − is View. **Hold − and + for 1.5 s to leave the game** (it also ends the session in the
cloud).

On the GamePad screen:

- Slide your finger to move the mouse pointer, anywhere on the screen, like a laptop touchpad. Tap for a left
  click; keep the finger still for a moment for a right click.
- **Keyboard** (top right) opens a US PC keyboard on both screens: tap the keys, or use the D-pad and A. B is
  backspace, X space, Y Shift, + Enter and − closes it. While it is open, the buttons don't reach the game.
- **Numbers** (top right) shows the connection's numbers: fps, Mbps, lost packets, sound, session time.

## Good to know

- 720p is the most the console can do at 60 fps. Some games change the server's screen resolution (Crash Bandicoot
  does when it goes full screen): UForce follows, with black bars if the new size isn't 16:9. The console can't
  decode more than 1920x1080 and does 1080p at only ~50 fps, so set such games to 1280x720.
- With the free membership, UForce warns you when 5 minutes are left and counts down the last minute. When the hour
  is up, GeForce NOW ends the session.
- The Wii U only has 2.4 GHz Wi-Fi, so short freezes can happen. If the picture stops for 3 s, the screen says so
  and UForce waits up to 20 s for it to come back on its own. If it doesn't, the game ends and the session is
  closed. UForce doesn't reconnect: GeForce NOW ended the session 3 minutes after every reconnect we tried (details
  in [NOTAS.md](NOTAS.md), in Spanish).
- Epic, Ubisoft and Xbox accounts can be linked to your NVIDIA account on play.geforcenow.com (Settings >
  Connections), so the games don't ask you to sign in.
- UForce keeps its files in `SD:/wiiu/uforce/`: `cuenta.json` is your signed-in session (**keep it private**: it
  lets whoever has it use your account; Options > Sign out deletes it), `ajustes.txt` the language, `caratulas/`
  the covers, and `salida.txt` the steps of the last time the app closed (if the console ever hangs when closing
  UForce, that file shows where).

## Build

With [devkitPro](https://devkitpro.org) (wiiu-dev, ppc-libopus, ppc-freetype, ppc-libpng, ppc-bzip2, ppc-brotli,
ppc-zlib):

    make -C wiiu/uforce

UForce uses its own Mbed TLS 2.28.8 (with DTLS-SRTP) and curl 8.7.1 built against it; they are already built in
`wiiu/libs/wiiu` (and `wiiu/libs/pc` for the PC tests). To build them again, unpack mbedtls-2.28.8 into
`wiiu/libs/src/` (and `wiiu/libs/src-pc/`), apply `wiiu/libs/parches/mbedtls-2.28.8-wiiu.patch` (or `-pc.patch`)
with `git apply -p1` from there, and run `wiiu/libs/build_wiiu.sh`.

The icon and splash screens (`wiiu/uforce/meta/`) are drawn by `python -I tools/arte/hacer_arte.py`.

## How it works

- `wiiu/uforce/source/gfn.c`: NVIDIA sign-in and the game library; `partida.c`: the cloud session (queue, ads)
  and the signalling; `ws.c`: WebSocket.
- `rtc/`: a small WebRTC of its own: STUN/ICE, DTLS-SRTP, SCTP data channels, a jitter buffer with NACK and
  transport-cc.
- `stream.c` (video, controls, the server's messages), `entrada.c` (controller, keyboard, mouse and rumble
  messages), `decodificador.c` / `sps.c` (H.264), `audio.c` (Opus through AX), `gpu.c` / `texto.c` (GX2 and the
  system font), `caratulas.c` / `imagen.c` (covers), `teclado_juego.c` (the PC keyboard), `idioma.c`
  (translations), `main.c` (screens and buttons).
- `tools/pc/` builds the console code for the PC and tests it against a fake GeForce NOW, without contacting NVIDIA:
  `probar_fase1.py` (sign-in and library), `probar_fase2.py` (playing: video, sound, controls, rumble, time notices,
  connection drops) and `revisar_idiomas.py` (translations).
- `tools/gfn_restest.py`: a minimal GeForce NOW client for the PC, in Python. `tools/udp_log.py` shows the log the
  console sends over the network.

The comments in the code, and the development notes in [NOTAS.md](NOTAS.md), are in Spanish.

## Thanks

[Kasumi](https://github.com/p0mpurin/Kasumi) (New 3DS) and [OpenNOW-Vita](https://github.com/OpenCloudGaming/OpenNOW-vita)
(PS Vita), GeForce NOW clients whose protocol UForce follows; [CloudNow](https://github.com/owenselles/CloudNow)
(Apple TV), for the rumble messages; [moonlight-wiiu](https://github.com/GaryOderNichts/moonlight-wiiu), whose
video shader UForce uses; and [GreenU](https://github.com/ImperioYoshi363/GreenU), its Xbox Cloud Gaming sibling.
UForce's code is its own; more in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Licence

GPL-3.0-or-later ([LICENSE](LICENSE)). The other software inside: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

UForce is an unofficial, non-commercial hobby project, provided as is. It is not affiliated with, endorsed by or
supported by NVIDIA or Nintendo. NVIDIA and GeForce NOW are trademarks of NVIDIA; Wii U is a trademark of
Nintendo.
