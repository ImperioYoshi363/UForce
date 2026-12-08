#!/bin/bash
# Compila mbedTLS 2.28.8 (con DTLS-SRTP) y curl 8.7.1 para la Wii U en wiiu/libs/wiiu (include + lib).
# curl se recompila contra esta mbedTLS porque DTLS-SRTP cambia el tamano de sus estructuras.
# Correr:  C:\devkitPro\msys2\usr\bin\bash.exe -l /c/wiiu-projects/wup-GreenU/wiiu/libs/build_wiiu.sh [mbedtls|curl]
set -e
export PATH=/opt/devkitpro/devkitPPC/bin:/opt/devkitpro/tools/bin:$PATH
L=/c/wiiu-projects/wup-GreenU/wiiu/libs
P=$L/wiiu
ARCHFLAGS="-mcpu=750 -meabi -mhard-float"
CPPF="-DESPRESSO -D__WIIU__ -D__WUT__ -I/opt/devkitpro/portlibs/wiiu/include -I/opt/devkitpro/portlibs/ppc/include -I/opt/devkitpro/wut/include"
mkdir -p $P/include $P/lib

if [ ! -f $P/lib/libmbedcrypto.a ] || [ "$1" = "mbedtls" ]; then
  echo "== mbedTLS"
  cd $L/src/mbedtls-2.28.8
  make -C library clean >/dev/null
  # -I$P/.. no: los headers de mbedTLS salen de su propio include/ (con DTLS-SRTP), antes que los de devkitPro
  make -C library -j4 CC=powerpc-eabi-gcc AR=powerpc-eabi-ar \
     CFLAGS="$ARCHFLAGS -O2 -ffunction-sections -fdata-sections -I../include $CPPF" static > $L/mbedtls.log 2>&1 \
     || { tail -30 $L/mbedtls.log; exit 1; }
  cp library/libmbedcrypto.a library/libmbedx509.a library/libmbedtls.a $P/lib/
  rm -rf $P/include/mbedtls && cp -r include/mbedtls $P/include/
fi

if [ ! -f $P/lib/libcurl.a ] || [ "$1" = "curl" ]; then
  echo "== curl"
  rm -rf $L/build-curl && mkdir -p $L/build-curl && cd $L/build-curl
  /c/wiiu-projects/_downloads/curl/curl-8.7.1/configure --prefix=$P --host=powerpc-eabi \
     --disable-shared --enable-static --disable-ipv6 --disable-unix-sockets --disable-threaded-resolver \
     --disable-manual --disable-pthreads --disable-socketpair --disable-ntlm-wb \
     --with-mbedtls=$P --with-zlib=/opt/devkitpro/portlibs/ppc --with-brotli=/opt/devkitpro/portlibs/ppc \
     --without-libpsl --without-zstd --without-nghttp2 --without-libidn2 \
     --disable-ldap --disable-rtsp --disable-dict --disable-telnet --disable-tftp --disable-pop3 \
     --disable-imap --disable-smtp --disable-gopher --disable-mqtt --disable-smb --disable-ftp --disable-file \
     --disable-websockets \
     CC=powerpc-eabi-gcc AR=powerpc-eabi-ar RANLIB=powerpc-eabi-ranlib \
     CFLAGS="$ARCHFLAGS -O2 -ffunction-sections -fdata-sections" \
     CPPFLAGS="-I$P/include $CPPF" \
     LDFLAGS="-L$P/lib -L/opt/devkitpro/portlibs/wiiu/lib -L/opt/devkitpro/portlibs/ppc/lib -L/opt/devkitpro/wut/lib -specs=/opt/devkitpro/wut/share/wut.specs" \
     LIBS="-lwut -lm" > configure.log 2>&1 || { tail -40 config.log; exit 1; }
  grep -E "SSL:|zlib:|brotli:|Protocols:|Features:" configure.log || true
  make -C lib -j4 > make.log 2>&1 || { grep -E "error|Error" make.log | head -30; exit 1; }
  make -C lib install > /dev/null
  make -C include install > /dev/null
fi
ls -la $P/lib
