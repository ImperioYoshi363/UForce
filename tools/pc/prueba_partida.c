// La partida de la consola tal cual (gfn.c, partida.c, ws.c, stream.c, audio.c, entrada.c y rtc/) en la PC, contra
// el NVIDIA falso de tools/pc/probar_fase2.py: inicia sesion, elige un juego de la biblioteca y lo juega como lo haria
// la pantalla (toma los cuadros de la cola y los guarda en un .h264 para revisarlos, mueve el control con una
// secuencia fija y anota la vibracion que llega). El sonido lo graba audio_pc.c en un WAV. Imprime en stdout una
// linea por cada cambio de estado; el registro de la app sale por stderr.
//
//   prueba_partida.exe BASE CARPETA JUEGO MODO [segundos]
//     BASE     http://127.0.0.1:PUERTO del servidor falso (login en /login, CloudMatch en /cloudmatch, /graphql)
//     CARPETA  donde va cuenta.json, salida.h264 y salida.wav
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

extern const char *audio_pc_wav; // audio_pc.c

static GfnInfo sInfo;

// El control durante la partida, contando desde el primer cuadro: de 1 a 1,6 s A + RT + la palanca izquierda; de
// 1,6 a 2,2 s B + Y + arriba + LT + la palanca derecha; lo demas suelto. (probar_fase2.py busca esto mismo.)
static void mando_de_prueba(uint64_t ms, EnMando *m)
{
   memset(m, 0, sizeof(*m));
   if (ms >= 1000 && ms < 1600) {
      m->botones = EN_A;
      m->rt = 255;
      m->lx = 16000;
      m->ly = -8000;
   } else if (ms >= 1600 && ms < 2200) {
      m->botones = EN_B | EN_Y | EN_ARRIBA;
      m->lt = 255;
      m->rx = -12000;
      m->ry = 20000;
   }
}

// El teclado y el raton, contando desde el primer cuadro: a los 2,5 s se escribe "Ab@1" y Enter; a los 3 s el raton
// se mueve (5000, -30) en dos llamadas (mas de lo que cabe en un mensaje: se parte) y hace clic izquierdo; a los
// 3,5 s se mueve (-40, 25) y a los 3,6 s hace clic derecho. (probar_fase2.py busca esto mismo.)
static int sPasoTeclado;

static void teclado_raton_de_prueba(uint64_t ms)
{
   if (sPasoTeclado == 0 && ms >= 2500) {
      for (const char *c = "Ab@1"; *c; c++) {
         uint16_t vk, scan, mods;
         if (en_tecla_de(*c, &vk, &scan, &mods)) {
            stream_tecla(vk, scan, mods);
         }
      }
      stream_tecla(0x0D, 0x1C, 0); // Enter
      sPasoTeclado = 1;
   } else if (sPasoTeclado == 1 && ms >= 3000) {
      stream_raton_mover(3000, -20);
      stream_raton_mover(2000, -10);
      stream_raton_boton(EN_RATON_IZQ, 1);
      stream_raton_boton(EN_RATON_IZQ, 0);
      sPasoTeclado = 2;
   } else if (sPasoTeclado == 2 && ms >= 3500) {
      stream_raton_mover(-40, 25);
      sPasoTeclado = 3;
   } else if (sPasoTeclado == 3 && ms >= 3600) {
      stream_raton_boton(EN_RATON_DER, 1);
      stream_raton_boton(EN_RATON_DER, 0);
      sPasoTeclado = 4;
   }
}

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
   static char wav[300];
   snprintf(wav, sizeof(wav), "%s/salida.wav", argv[2]);
   audio_pc_wav = wav;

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
   int limite = 0;                                  // ya se imprimio el limite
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
         if (sInfo.sesionDesdeMs && !limite) {
            limite = 1;
            printf("LIMITE %d s\n", sInfo.limiteS);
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
            sPasoTeclado = 0;
            printf("PRIMER CUADRO | %d bytes | %s\n", c.largo, c.clave ? "IDR" : "no IDR");
         }
         stream_soltar_cuadro();
      }
      // el control y la vibracion, como botones_juego y vibrar en main.c
      if (sInfo.estado == GFN_JUGANDO && primerCuadro) {
         EnMando m;
         mando_de_prueba(gfn_ahora_ms() - primerCuadro, &m);
         stream_mando(&m);
         teclado_raton_de_prueba(gfn_ahora_ms() - primerCuadro);
      }
      int codigo, seg;
      if (stream_tomar_aviso_tiempo(&codigo, &seg)) {
         printf("AVISO TIEMPO codigo %d | %d s\n", codigo, seg);
      }
      uint32_t falta;
      if (stream_tomar_falta(&falta)) {
         printf("FALTA %u s\n", (unsigned)(falta / 1000));
      }
      StVibracion vib;
      if (stream_tomar_vibracion(&vib)) {
         printf("VIBRACION fuerte %u | debil %u\n", (unsigned)vib.fuerte, (unsigned)vib.debil);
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
      if (strcmp(modo, "jugar") == 0 && !dejado && primerCuadro && gfn_ahora_ms() - primerCuadro >= 1000u * segundos &&
          sInfo.estado == GFN_JUGANDO) {
         PcEstad s;
         uint32_t cola, desbordes;
         stream_estad(&s, &cola, &desbordes);
         printf("CUADROS %u | claves %u | bytes %llu | desbordes %u\n", cuadros, claves, (unsigned long long)bytes,
                desbordes);
         printf("ESTAD paqVideo %u | tirados %u | nacks %u | recuperados %u | rtx %u | rtxRelleno %u | twcc %u | "
                "plis %u | srtpMalos %u | resincronias %u\n",
                s.paqVideo, s.tirados, s.nacks, s.recuperados, s.rtx, s.rtxRelleno, s.twcc, s.plis, s.srtpMalos,
                s.resincronias);
         StEstadExtra x;
         stream_estad_extra(&x);
         printf("EXTRA version %d | informes %u | saltados %u | vibraciones %u | audio %u | perdidos %u | "
                "errores %u | tocando %d | teclas %u | clics %u | movimientos %u | eventos_perdidos %u\n",
                x.version, x.informes, x.saltados, x.vibraciones, x.audio.paquetes, x.audio.perdidos,
                x.audio.errores, x.audio.activo, x.teclas, x.clics, x.movimientos, x.eventosPerdidos);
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
