#!/bin/bash
# Compila con el gcc de MSYS2 UCRT64, su libcurl y libopus y la mbedTLS para PC de wiiu/libs/pc (la de GreenU):
#   tools/pc/prueba_gfn.exe      inicio de sesion y biblioteca (fase 1), contra tools/pc/probar_fase1.py
#   tools/pc/prueba_partida.exe  jugar (fases 2 y 3): CloudMatch, la fila, la senalizacion, el video WebRTC, el
#                                sonido, los controles y la vibracion, contra tools/pc/probar_fase2.py
# Los dos con lo de la consola tal cual (gfn.c, partida.c, ws.c, stream.c, audio.c, entrada.c, rtc/, red.c...),
# coreinit y whb imitados (shim/), los sockets de rtc/plat.h en Winsock (plat_pc.c) y las voces de AX imitadas
# (audio_pc.c, que graba lo que sonaria en un WAV). Los encabezados de mbedTLS son los de wiiu/libs/pc; curl.h y
# opus.h son los de MSYS2.
# Correr con el bash de devkitPro o de MSYS2.
set -e
export PATH=/c/msys64/ucrt64/bin:$PATH
R=/c/wiiu-projects/wup-UForce
U=$R/wiiu/uforce/source
S=$U/rtc
T=$R/tools/pc
OPC="-O2 -g -Wall -Wextra -Wno-unused-parameter -DGFN_PRUEBA_PC -I$T/shim -include $T/shim/shim.h -I$U -I$S \
   -I$R/wiiu/libs/pc/include"
APP="$U/gfn.c $U/partida.c $U/ws.c $U/stream.c $U/audio.c $U/entrada.c $U/red.c $U/json.c $U/idioma.c \
   $U/ajustes.c $S/stun.c $S/dtls.c $S/srtp.c $S/sctp.c $S/jitter.c $S/pc.c $T/plat_pc.c $T/audio_pc.c"
LIBS="-lcurl -L$R/wiiu/libs/pc/lib -lmbedtls -lmbedx509 -lmbedcrypto -Wl,-Bstatic -lopus -Wl,-Bdynamic -lws2_32 \
   -lbcrypt"
gcc $OPC $APP $T/prueba_gfn.c $LIBS -o $T/prueba_gfn.exe
echo "listo: $T/prueba_gfn.exe"
gcc $OPC $APP $T/prueba_partida.c $LIBS -o $T/prueba_partida.exe
echo "listo: $T/prueba_partida.exe"
