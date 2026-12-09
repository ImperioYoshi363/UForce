# Third-party notices

UForce is GPL-3.0-or-later ([LICENSE](LICENSE)). It is built with the software below; their licence texts are in
[licenses/](licenses/) (stb_image's is at the end of its own file, the QR Code generator's at the top of its own
files, the GPL is [LICENSE](LICENSE)).

## Inside the app (uforce.wuhb)

| Software | Where | Licence |
| --- | --- | --- |
| NV12-to-RGB shader from [moonlight-wiiu](https://github.com/GaryOderNichts/moonlight-wiiu) (GaryOderNichts), unchanged | `wiiu/uforce/source/shaders/display.h`; its source in `wiiu/uforce/shaders_fuente/` | GPL-3.0 ([LICENSE](LICENSE)) |
| [QR Code generator library](https://www.nayuki.io/page/qr-code-generator-library) (Project Nayuki), C version, unchanged | `wiiu/uforce/source/qrcodegen.c`, `qrcodegen.h` | MIT (top of the files) |
| [stb_image](https://github.com/nothings/stb) 2.34 (Sean Barrett) | `wiiu/uforce/source/stb_image.h` | MIT or public domain (end of the file) |
| [Mbed TLS](https://github.com/Mbed-TLS/mbedtls) 2.28.8, changed: DTLS-SRTP on, no `timing.c`, a Wii U entropy source ([patches](wiiu/libs/parches/)) | `wiiu/libs/wiiu`, `wiiu/libs/pc` (the PC build, for the tests in `tools/pc`) | Apache-2.0 ([licenses/mbedtls-Apache-2.0.txt](licenses/mbedtls-Apache-2.0.txt)) |
| [curl](https://curl.se) 8.7.1 | `wiiu/libs/wiiu` | curl licence ([licenses/curl.txt](licenses/curl.txt)) |
| [Opus](https://opus-codec.org) 1.6.1 | devkitPro portlibs | BSD-3-Clause ([licenses/opus-BSD.txt](licenses/opus-BSD.txt)) |
| [FreeType](https://freetype.org) 2.14.1, used under the FreeType License | devkitPro portlibs | FTL ([licenses/freetype-FTL.txt](licenses/freetype-FTL.txt)) |
| [zlib](https://zlib.net) 1.3.1 | devkitPro portlibs | zlib ([licenses/zlib.txt](licenses/zlib.txt)) |
| [Brotli](https://github.com/google/brotli) 1.2.0 | devkitPro portlibs | MIT ([licenses/brotli-MIT.txt](licenses/brotli-MIT.txt)) |
| [libpng](http://www.libpng.org) 1.6.55 | devkitPro portlibs | libpng-2.0 ([licenses/libpng.txt](licenses/libpng.txt)) |
| [bzip2](https://sourceware.org/bzip2/) 1.0.8 | devkitPro portlibs | bzip2 licence ([licenses/bzip2.txt](licenses/bzip2.txt)) |
| [wut](https://github.com/devkitPro/wut) 1.9.2 (the Wii U SDK: coreinit, GX2, VPAD, AX, WHB...) | devkitPro | zlib |
| devkitPPC runtime (newlib, libgcc) | devkitPro | newlib's licences; libgcc under the GCC Runtime Library Exception |

Portions of this software are copyright © 2025 The FreeType Project (https://freetype.org). All rights reserved.

The root certificates in `wiiu/uforce/source/certificados.h` are public CA certificates (from the Windows root
store and the Mozilla CA bundle that comes with devkitPro's MSYS2), used to check NVIDIA's servers.

## Used as a reference, not shipped

- [GreenU](https://github.com/ImperioYoshi363/GreenU) (GPL-3.0), the same author's Xbox Cloud Gaming client: UForce
  reuses its interface, network, covers and drawing code.
- [Kasumi](https://github.com/p0mpurin/Kasumi) (GPL-3.0), a GeForce NOW client for the New 3DS, and
  [OpenNOW-Vita](https://github.com/OpenCloudGaming/OpenNOW-vita) (MPL-2.0), one for the PS Vita: UForce follows
  the GeForce NOW protocol they use (device-code sign-in with the same client ID, CloudMatch, the GraphQL library,
  the controller, keyboard and mouse messages on `input_channel_v1`, with the US-layout key codes). UForce's code is written anew in C; `tools/gfn_restest.py`
  follows the same protocol in Python.
- [CloudNow](https://github.com/owenselles/CloudNow) (MIT), a GeForce NOW client for Apple TV: UForce reads the
  rumble messages in the layouts its decoder (`GFNHapticsDecoder.swift`) describes; no code is copied.
- [moonlight-wiiu](https://github.com/GaryOderNichts/moonlight-wiiu) (GPL-3.0): how it sets up the Wii U's H.264
  decoder and GX2.

## Tools for the PC (not shipped)

`tools/gfn_restest.py`, `tools/gfn_falso.py` and `tools/pc/probar_fase2.py` use [aiortc](https://github.com/aiortc/aiortc) and
[PyAV](https://github.com/PyAV-Org/PyAV); `tools/arte/hacer_arte.py` uses [Pillow](https://python-pillow.org) and
the Aileron font that comes with it ([dotcolon.net](https://dotcolon.net/fonts/aileron)); `tools/pc/prueba_gfn.exe` and
`prueba_partida.exe` link MSYS2's [curl](https://curl.se) and the PC build of Mbed TLS above. Install the
Python packages and MSYS2's curl separately.

## Trademarks

NVIDIA, GeForce and GeForce NOW are trademarks of NVIDIA. Wii U and Wii U GamePad are trademarks of Nintendo. Store
names shown in the app (Steam, Epic Games Store, Ubisoft Connect, EA app, GOG, Battle.net, Xbox, Rockstar) are
trademarks of their owners. UForce is not affiliated with, endorsed by or supported by NVIDIA, Nintendo or any of
them.
