#!/bin/bash
# Compila con el gcc de MSYS2 UCRT64 y su libcurl:
#   tools/pc/prueba_gfn.exe  gfn.c, red.c, json.c, idioma.c y plat_wiiu.c de la consola tal cual, con coreinit y
#                            whb imitados (shim/), contra los servidores falsos de tools/pc/probar_fase1.py
# Los encabezados de mbedTLS (solo tipos: red.c le pone la tolerancia de hora) son los de wiiu/libs/wiiu; van
# despues de los del sistema (-idirafter) para que curl.h sea el de la PC.
# Correr con el bash de devkitPro o de MSYS2.
set -e
export PATH=/c/msys64/ucrt64/bin:$PATH
R=/c/wiiu-projects/wup-UForce
U=$R/wiiu/uforce/source
T=$R/tools/pc
gcc -O2 -g -Wall -Wextra -Wno-unused-parameter -DGFN_PRUEBA_PC -I$T/shim -include $T/shim/shim.h -I$U \
   -idirafter $R/wiiu/libs/wiiu/include \
   $U/gfn.c $U/red.c $U/json.c $U/idioma.c $U/plat_wiiu.c $T/prueba_gfn.c -lcurl -o $T/prueba_gfn.exe
echo "listo: $T/prueba_gfn.exe"
