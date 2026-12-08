// La partida de la consola tal cual (gfn.c, partida.c, ws.c, stream.c y rtc/) en la PC, contra el NVIDIA falso de
// tools/pc/probar_fase2.py: inicia sesion, elige un juego de la biblioteca y lo juega como lo haria la pantalla
// (toma los cuadros de la cola y los guarda en un .h264 para revisarlos). Imprime en stdout una linea por cada
// cambio de estado; el registro de la app sale por stderr.
//
//   prueba_partida.exe BASE CARPETA JUEGO MODO [segundos]
//     BASE     http://127.0.0.1:PUERTO del servidor falso (login en /login, CloudMatch en /cloudmatch, /graphql)
//     CARPETA  donde va cuenta.json y salida.h264
//     JUEGO    el nombre del juego en la biblioteca (se juega su tienda elegida)
//     MODO     jugar    jugar 'segundos' (8 si no se dice) despues del primer cuadro y luego dejar (- y +)
//              cancelar dejar en cuanto se vea un lugar en la fila (B)
//              fin      esperar a GFN_FIN_JUEGO y volver a la lista (A)
#include "gfn.h"
#include "idioma.h"
#include "red.h"
#include "stream.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

static GfnInfo sInfo;

static const char *NOMBRES[] = {"TRABAJANDO", "CODIGO", "LISTO", "ERROR", "PREPARANDO", "JUGANDO", "FIN"};

static void imprimir_estado(void)
{
   switch (sInfo.estado) {
   case GFN_TRABAJANDO:
      printf("ESTADO TRABAJANDO | %s\n", sInfo.paso);
      break;
   case GFN_CODIGO:
      printf("ESTADO CODIGO | %s\n", sInfo.codigo);
      break;
   case GFN_LISTO:
      printf("ESTADO LISTO | %d juegos\n", sInfo.numJuegos);
      break;
   case GFN_ERROR:
      printf("ESTADO ERROR | %s | %s\n", sInfo.error, sInfo.detalle);
      break;
   case GFN_PREPARANDO:
      printf("ESTADO PREPARANDO | %s | %s | fila %d | lugar %s\n", sInfo.juego, sInfo.paso, sInfo.fila,
             sInfo.lugarJuego);
      break;
   case GFN_JUGANDO:
      printf("ESTADO JUGANDO | %s | lugar %s\n", sInfo.juego, sInfo.lugarJuego);
      break;
   case GFN_FIN_JUEGO:
      printf("ESTADO FIN | %s | %s | %s\n", sInfo.juego, sInfo.error, sInfo.detalle);
      break;
   }
}

int main(int argc, char **argv)
{
   if (argc < 5) {
      fprintf(stderr, "uso: prueba_partida.exe BASE CARPETA JUEGO jugar|cancelar|fin [segundos]\n");
      return 1;
   }
   setvbuf(stdout, NULL, _IONBF, 0);
   const char *juego = argv[3], *modo = argv[4];
   int segundos = argc > 5 ? atoi(argv[5]) : 8;
   char login[160], cm[160], gq[160], ruta[300];
   snprintf(login, sizeof(login), "%s/login", argv[1]);
   snprintf(cm, sizeof(cm), "%s/cloudmatch", argv[1]);
   snprintf(gq, sizeof(gq), "%s/graphql", argv[1]);
   gfn_prueba_urls(login, cm, gq, argv[2]);
   snprintf(ruta, sizeof(ruta), "%s/salida.h264", argv[2]);

   red_iniciar();
   stream_iniciar();
   if (gfn_iniciar() != 0) {
      printf("FALLO gfn_iniciar\n");
      return 1;
   }
   gfn_conectar();

   FILE *h264 = NULL;
   uint32_t version = 0, cuadros = 0, claves = 0;
   uint64_t bytes = 0, primerCuadro = 0;
   int pedido = 0, dejado = 0, vuelto = 0, res = 3; // 3 = se acabo el tiempo
   GfnEstado antes = GFN_TRABAJANDO;
   for (int ms = 0; ms < 150000; ms += 5) {
      gfn_info(&sInfo);
      if (sInfo.version != version) {
         version = sInfo.version;
         imprimir_estado();
         if (sInfo.estado != antes) {
            fprintf(stderr, "[prueba] %s -> %s\n", NOMBRES[antes], NOMBRES[sInfo.estado]);
            antes = sInfo.estado;
         }
      }
      // la cola de cuadros, como el hilo principal de la consola
      StCuadro c;
      while (stream_tomar_cuadro(&c)) {
         if (!h264) {
            h264 = fopen(ruta, "wb");
         }
         if (h264) {
            fwrite(c.datos, 1, (size_t)c.largo, h264);
         }
         cuadros++;
         claves += c.clave != 0;
         bytes += (uint64_t)c.largo;
         if (!primerCuadro) {
            primerCuadro = gfn_ahora_ms();
            printf("PRIMER CUADRO | %d bytes | %s\n", c.largo, c.clave ? "IDR" : "no IDR");
         }
         stream_soltar_cuadro();
      }

      if (sInfo.estado == GFN_ERROR) {
         res = 2;
         break;
      }
      if (sInfo.estado == GFN_LISTO && !pedido) {
         int i = 0;
         while (i < sInfo.numJuegos && strcmp(sInfo.juegos[i].nombre, juego) != 0) {
            i++;
         }
         if (i == sInfo.numJuegos) {
            printf("NO ESTA %s\n", juego);
            res = 4;
            break;
         }
         const GfnJuego *j = &sInfo.juegos[i];
         printf("JUGAR %s | %s %s\n", j->nombre, j->var[j->elegida].tienda, j->var[j->elegida].id);
         pedido = 1;
         gfn_jugar(i, j->elegida);
         continue;
      }
      if (strcmp(modo, "cancelar") == 0 && !dejado && sInfo.estado == GFN_PREPARANDO && sInfo.fila > 0) {
         printf("CANCELO (B) en el lugar %d\n", sInfo.fila);
         dejado = 1;
         gfn_dejar();
      }
      if (strcmp(modo, "jugar") == 0 && !dejado && primerCuadro && gfn_ahora_ms() - primerCuadro >= 1000u * segundos) {
         PcEstad s;
         uint32_t cola, desbordes;
         stream_estad(&s, &cola, &desbordes);
         printf("CUADROS %u | claves %u | bytes %llu | desbordes %u\n", cuadros, claves, (unsigned long long)bytes,
                desbordes);
         printf("ESTAD paqVideo %u | tirados %u | nacks %u | recuperados %u | rtx %u | rtxRelleno %u | twcc %u | "
                "plis %u | srtpMalos %u | resincronias %u\n",
                s.paqVideo, s.tirados, s.nacks, s.recuperados, s.rtx, s.rtxRelleno, s.twcc, s.plis, s.srtpMalos,
                s.resincronias);
         printf("DEJO (- y +)\n");
         dejado = 1;
         gfn_dejar();
      }
      if (sInfo.estado == GFN_FIN_JUEGO && !vuelto) {
         printf("VUELVO (A)\n");
         vuelto = 1;
         gfn_volver();
      }
      if (pedido && sInfo.estado == GFN_LISTO && (dejado || vuelto)) {
         res = 0;
         break;
      }
      Sleep(5);
   }
   if (h264) {
      fclose(h264);
   }
   int t = gfn_terminar();
   printf("FIN %d (hilo %s) | cuadros %u\n", res, t == 0 ? "terminado" : "NO termino", cuadros);
   red_terminar();
   return res;
}
