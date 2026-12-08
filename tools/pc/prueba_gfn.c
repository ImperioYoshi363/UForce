// gfn.c (y red.c) de la consola tal cual, en la PC, contra servidores falsos (tools/pc/probar_fase1.py): el inicio
// de sesion con codigo, la sesion guardada, el servidor y la biblioteca. Imprime en stdout una linea por cada
// cambio de estado, para que probar_fase1.py la revise; el registro de la app sale por stderr.
//
//   prueba_gfn.exe BASE CARPETA [cerrar] [idioma]
//     BASE     http://127.0.0.1:PUERTO del servidor falso (login en /login, CloudMatch en /cloudmatch, /graphql)
//     CARPETA  donde va cuenta.json
//     cerrar   al llegar a la biblioteca, cerrar sesion y esperar a la biblioteca otra vez
//     idioma   es, en, pt o fr (los textos de la pantalla)
#include "gfn.h"
#include "idioma.h"
#include "red.h"

#include <mbedtls/ssl.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

// red.c le pone a mbedTLS la tolerancia de la hora de la consola; en la PC curl no usa mbedTLS (y el servidor
// falso es HTTP), asi que esto nunca se llama.
void mbedtls_ssl_conf_verify(mbedtls_ssl_config *conf, int (*f_vrfy)(void *, mbedtls_x509_crt *, int, uint32_t *),
                             void *p_vrfy)
{
   (void)conf;
   (void)f_vrfy;
   (void)p_vrfy;
}

static GfnInfo sInfo;

int main(int argc, char **argv)
{
   if (argc < 3) {
      fprintf(stderr, "uso: prueba_gfn.exe BASE CARPETA [cerrar] [idioma]\n");
      return 1;
   }
   setvbuf(stdout, NULL, _IONBF, 0);
   int cerrar = 0;
   for (int i = 3; i < argc; i++) {
      if (strcmp(argv[i], "cerrar") == 0) {
         cerrar = 1;
      } else if (idioma_de_clave(argv[i]) >= 0) {
         idioma_poner(idioma_de_clave(argv[i]));
      }
   }
   char login[160], cm[160], gq[160];
   snprintf(login, sizeof(login), "%s/login", argv[1]);
   snprintf(cm, sizeof(cm), "%s/cloudmatch", argv[1]);
   snprintf(gq, sizeof(gq), "%s/graphql", argv[1]);
   gfn_prueba_urls(login, cm, gq, argv[2]);

   red_iniciar();
   if (gfn_iniciar() != 0) {
      printf("FALLO gfn_iniciar\n");
      return 1;
   }
   gfn_conectar();
   uint32_t version = 0;
   int listos = 0, res = 3; // 3 = se acabo el tiempo
   for (int ms = 0; ms < 60000; ms += 20) {
      gfn_info(&sInfo);
      if (sInfo.version != version) {
         version = sInfo.version;
         switch (sInfo.estado) {
         case GFN_TRABAJANDO:
            printf("ESTADO TRABAJANDO | %s\n", sInfo.paso);
            break;
         case GFN_CODIGO:
            printf("ESTADO CODIGO | %s | %s | %s | %llu s\n", sInfo.codigo, sInfo.pagina, sInfo.enlace,
                   (unsigned long long)((sInfo.venceMs - gfn_ahora_ms() + 500) / 1000));
            break;
         case GFN_LISTO:
            printf("ESTADO LISTO | %d juegos | cuenta %s | servidor %s\n", sInfo.numJuegos, sInfo.cuenta,
                   sInfo.servidor);
            for (int i = 0; i < sInfo.numJuegos; i++) {
               const GfnJuego *j = &sInfo.juegos[i];
               printf("JUEGO %s | %s | elegida %d", j->nombre, j->imagen, j->elegida);
               for (int k = 0; k < j->numVariantes; k++) {
                  printf(" | %s %s (%s)%s", j->var[k].tienda, j->var[k].id, gfn_nombre_tienda(j->var[k].tienda),
                         j->var[k].jugado ? " jugado" : "");
               }
               printf("\n");
            }
            break;
         case GFN_ERROR:
            printf("ESTADO ERROR | %s | %s\n", sInfo.error, sInfo.detalle);
            break;
         }
         if (sInfo.estado == GFN_LISTO) {
            listos++;
            if (cerrar && listos == 1) {
               printf("CERRANDO SESION\n");
               gfn_cerrar_sesion();
            } else {
               res = 0;
               break;
            }
         } else if (sInfo.estado == GFN_ERROR) {
            res = 2;
            break;
         }
      }
      Sleep(20);
   }
   int t = gfn_terminar();
   printf("FIN %d (hilo %s)\n", res, t == 0 ? "terminado" : "NO termino");
   red_terminar();
   return res;
}
