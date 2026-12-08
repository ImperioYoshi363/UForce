#include "idioma.h"

#include <string.h>

static volatile int sIdioma = IDIOMA_ES;

static const struct
{
   const char *nombre, *clave, *locale;
} IDIOMAS[NUM_IDIOMAS] = {
   {"Español", "es", "es-MX"},
   {"English", "en", "en-US"},
   {"Português", "pt", "pt-BR"},
   {"Français", "fr", "fr-FR"},
};

// Cada fila: espanol (la clave, igual que en el codigo), ingles, portugues (Brasil), frances.
static const struct
{
   const char *es, *t[NUM_IDIOMAS - 1];
} TEXTOS[] = {
   // ---- main.c: comunes
   {"GeForce NOW en tu Wii U", {"GeForce NOW on your Wii U", "GeForce NOW no seu Wii U", "GeForce NOW sur ta Wii U"}},
   {"Servidor: %s", {"Server: %s", "Servidor: %s", "Serveur : %s"}},
   {"HOME: salir", {"HOME: quit", "HOME: sair", "HOME : quitter"}},
   {"Presiona A para intentar de nuevo",
    {"Press A to try again", "Pressione A para tentar de novo", "Appuie sur A pour réessayer"}},

   // ---- main.c: inicio de sesion
   {"Inicia sesión con tu cuenta de NVIDIA",
    {"Sign in with your NVIDIA account", "Entre com sua conta NVIDIA", "Connecte-toi avec ton compte NVIDIA"}},
   {"1. En tu celular o computadora abre esta página:",
    {"1. On your phone or computer, open this page:", "1. No seu celular ou computador, abra esta página:",
     "1. Sur ton téléphone ou ordinateur, ouvre cette page :"}},
   {"2. Escribe este código:", {"2. Enter this code:", "2. Digite este código:", "2. Saisis ce code :"}},
   {"O escanea este código con tu celular: abre la página con el código ya puesto.",
    {"Or scan this code with your phone: it opens the page with the code already filled in.",
     "Ou escaneie este código com o celular: ele abre a página com o código já preenchido.",
     "Ou scanne ce code avec ton téléphone : il ouvre la page avec le code déjà saisi."}},
   {"O escanea este código con tu celular para abrir la página.",
    {"Or scan this code with your phone to open the page.",
     "Ou escaneie este código com o celular para abrir a página.",
     "Ou scanne ce code avec ton téléphone pour ouvrir la page."}},
   {"Esperando a que inicies sesión. El código vence en %u:%02u.",
    {"Waiting for you to sign in. The code expires in %u:%02u.",
     "Aguardando você entrar. O código expira em %u:%02u.", "En attente de ta connexion. Le code expire dans %u:%02u."}},

   // ---- main.c: biblioteca
   {"Tu biblioteca (%d)", {"Your library (%d)", "Sua biblioteca (%d)", "Ta bibliothèque (%d)"}},
   {"Tu biblioteca de GeForce NOW está vacía. Agrega juegos en play.geforcenow.com o en la app de GeForce NOW (o "
    "conecta tus tiendas, como Steam) y luego elige «Actualizar la lista de juegos» en Opciones (+).",
    {"Your GeForce NOW library is empty. Add games at play.geforcenow.com or in the GeForce NOW app (or connect your "
     "stores, like Steam), then choose \"Refresh the game list\" in Options (+).",
     "Sua biblioteca do GeForce NOW está vazia. Adicione jogos em play.geforcenow.com ou no app do GeForce NOW (ou "
     "conecte suas lojas, como a Steam) e depois escolha \"Atualizar a lista de jogos\" em Opções (+).",
     "Ta bibliothèque GeForce NOW est vide. Ajoute des jeux sur play.geforcenow.com ou dans l'appli GeForce NOW (ou "
     "connecte tes boutiques, comme Steam), puis choisis « Actualiser la liste des jeux » dans Options (+)."}},
   {"Resultados para «%s» (%d)",
    {"Results for \"%s\" (%d)", "Resultados para \"%s\" (%d)", "Résultats pour « %s » (%d)"}},
   {"%d de %d", {"%d of %d", "%d de %d", "%d sur %d"}},
   {"Ningún juego coincide con «%s»",
    {"No game matches \"%s\"", "Nenhum jogo corresponde a \"%s\"", "Aucun jeu ne correspond à « %s »"}},
   {"1 juego", {"1 game", "1 jogo", "1 jeu"}},
   {"%d juegos", {"%d games", "%d jogos", "%d jeux"}},
   {"Escribe parte del nombre",
    {"Type part of the name", "Digite parte do nome", "Saisis une partie du nom"}},
   {"Espacio", {"Space", "Espaço", "Espace"}},
   {"Borrar", {"Delete", "Apagar", "Effacer"}},
   {"Listo", {"Done", "Pronto", "OK"}},

   // ---- main.c: ficha del juego
   {"En tu biblioteca desde:", {"In your library from:", "Na sua biblioteca pela:", "Dans ta bibliothèque via :"}},
   {"ya jugado · ID %s", {"played · ID %s", "já jogado · ID %s", "déjà joué · ID %s"}},
   {"Jugar llega en la fase 2 de UForce. Por ahora la app inicia sesión y muestra tu biblioteca.",
    {"Playing comes in UForce phase 2. For now the app signs in and shows your library.",
     "Jogar chega na fase 2 do UForce. Por enquanto o app entra na sua conta e mostra sua biblioteca.",
     "Jouer arrive avec la phase 2 d'UForce. Pour l'instant, l'appli se connecte et affiche ta bibliothèque."}},
   {"Jugar todavía no está disponible: llega en la fase 2 de UForce.",
    {"Playing is not available yet: it comes in UForce phase 2.",
     "Jogar ainda não está disponível: chega na fase 2 do UForce.",
     "Jouer n'est pas encore disponible : ça arrive avec la phase 2 d'UForce."}},

   // ---- main.c: opciones
   {"Opciones", {"Options", "Opções", "Options"}},
   {"Idioma", {"Language", "Idioma", "Langue"}},
   {"Actualizar la lista de juegos", {"Refresh the game list", "Atualizar a lista de jogos", "Actualiser la liste des jeux"}},
   {"Cerrar sesión", {"Sign out", "Sair da conta", "Se déconnecter"}},
   {"Presiona A otra vez para cerrar la sesión",
    {"Press A again to sign out", "Pressione A de novo para sair da conta", "Appuie de nouveau sur A pour te déconnecter"}},
   {"Presiona X otra vez para cerrar la sesión",
    {"Press X again to sign out", "Pressione X de novo para sair da conta", "Appuie de nouveau sur X pour te déconnecter"}},

   // ---- main.c: pie de pantalla
   {"A: escribir     B: borrar     +: listo",
    {"A: type     B: delete     +: done", "A: digitar     B: apagar     +: pronto", "A : saisir     B : effacer     + : OK"}},
   {"A: elegir     B: volver", {"A: select     B: back", "A: escolher     B: voltar", "A : choisir     B : retour"}},
   {"A: jugar     Arriba/Abajo: tienda     B: volver",
    {"A: play     Up/Down: store     B: back", "A: jogar     Cima/Baixo: loja     B: voltar",
     "A : jouer     Haut/Bas : boutique     B : retour"}},
   {"A: jugar     B: volver", {"A: play     B: back", "A: jogar     B: voltar", "A : jouer     B : retour"}},
   {"A: ver     Y: buscar     B: quitar la búsqueda     +: opciones",
    {"A: view     Y: search     B: clear search     +: options", "A: ver     Y: buscar     B: limpar a busca     +: opções",
     "A : voir     Y : chercher     B : effacer la recherche     + : options"}},
   {"A: ver     Y: buscar     +: opciones",
    {"A: view     Y: search     +: options", "A: ver     Y: buscar     +: opções", "A : voir     Y : chercher     + : options"}},
   {"A: reintentar     X: cerrar sesión     +: opciones",
    {"A: retry     X: sign out     +: options", "A: tentar de novo     X: sair da conta     +: opções",
     "A : réessayer     X : se déconnecter     + : options"}},

   // ---- gfn.c: pasos
   {"Preparando...", {"Preparing...", "Preparando...", "Préparation..."}},
   {"Renovando tu sesión...", {"Renewing your session...", "Renovando sua sessão...", "Renouvellement de ta session..."}},
   {"Pidiendo un código para iniciar sesión...",
    {"Requesting a sign-in code...", "Pedindo um código para entrar...", "Demande d'un code de connexion..."}},
   {"Buscando tu servidor de GeForce NOW...",
    {"Finding your GeForce NOW server...", "Procurando seu servidor do GeForce NOW...",
     "Recherche de ton serveur GeForce NOW..."}},
   {"Buscando tus juegos...", {"Loading your games...", "Carregando seus jogos...", "Chargement de tes jeux..."}},

   // ---- gfn.c: errores
   {"No se pudo conectar con NVIDIA",
    {"Could not connect to NVIDIA", "Não foi possível conectar à NVIDIA", "Impossible de se connecter à NVIDIA"}},
   {"No se pudo pedir el código de inicio de sesión",
    {"Could not request the sign-in code", "Não foi possível pedir o código para entrar",
     "Impossible de demander le code de connexion"}},
   {"NVIDIA no mandó el código",
    {"NVIDIA did not send the code", "A NVIDIA não enviou o código", "NVIDIA n'a pas envoyé le code"}},
   {"Falta user_code, device_code o verification_uri",
    {"user_code, device_code or verification_uri is missing", "Falta user_code, device_code ou verification_uri",
     "user_code, device_code ou verification_uri manquant"}},
   {"Se perdió la conexión mientras esperaba el código",
    {"The connection was lost while waiting for the code", "A conexão caiu enquanto esperava o código",
     "La connexion a été perdue pendant l'attente du code"}},
   {"Se canceló el inicio de sesión",
    {"Sign-in was cancelled", "A entrada foi cancelada", "La connexion a été annulée"}},
   {"En la página se eligió no dar permiso. Presiona A para intentar de nuevo.",
    {"Permission was declined on the page. Press A to try again.",
     "Na página foi escolhido não dar permissão. Pressione A para tentar de novo.",
     "L'autorisation a été refusée sur la page. Appuie sur A pour réessayer."}},
   {"NVIDIA rechazó el inicio de sesión",
    {"NVIDIA rejected the sign-in", "A NVIDIA recusou a entrada", "NVIDIA a refusé la connexion"}},
   {"No se pudo leer tu biblioteca de juegos",
    {"Could not load your game library", "Não foi possível carregar sua biblioteca de jogos",
     "Impossible de charger ta bibliothèque de jeux"}},
   {"Sin respuesta del servidor: %s",
    {"No answer from the server: %s", "Sem resposta do servidor: %s", "Pas de réponse du serveur : %s"}},
   {"HTTP %ld, pero la respuesta no es JSON: %.120s",
    {"HTTP %ld, but the answer is not JSON: %.120s", "HTTP %ld, mas a resposta não é JSON: %.120s",
     "HTTP %ld, mais la réponse n'est pas du JSON : %.120s"}},
   {"La fecha de la consola está atrasada",
    {"The console's date is behind", "A data do console está atrasada", "La date de la console est en retard"}},
   {"La fecha de la consola está adelantada",
    {"The console's date is ahead", "A data do console está adiantada", "La date de la console est en avance"}},
   {"La consola dice que hoy es %s, y con esa fecha los certificados de NVIDIA %s. Pon la fecha y la hora correctas "
    "en Configuración de la consola (Fecha y hora) y presiona A.",
    {"The console says today is %s, and with that date NVIDIA's certificates %s. Set the correct date and time in "
     "System Settings (Date and Time) and press A.",
     "O console diz que hoje é %s, e com essa data os certificados da NVIDIA %s. Ajuste a data e a hora em "
     "Configurações do console (Data e hora) e pressione A.",
     "La console indique que nous sommes le %s, et avec cette date les certificats de NVIDIA %s. Règle la date et "
     "l'heure dans les Paramètres de la console (Date et heure) et appuie sur A."}},
   {"todavía no son válidos", {"are not valid yet", "ainda não são válidos", "ne sont pas encore valides"}},
   {"ya vencieron", {"have already expired", "já expiraram", "ont déjà expiré"}},

   // ---- red.c: la fecha de la consola (mismo orden de datos en todos)
   {"%d de %s de %d, %d:%02d", {"%d %s %d, %d:%02d", "%d de %s de %d, %d:%02d", "%d %s %d, %d:%02d"}},
   {"enero", {"January", "janeiro", "janvier"}},
   {"febrero", {"February", "fevereiro", "février"}},
   {"marzo", {"March", "março", "mars"}},
   {"abril", {"April", "abril", "avril"}},
   {"mayo", {"May", "maio", "mai"}},
   {"junio", {"June", "junho", "juin"}},
   {"julio", {"July", "julho", "juillet"}},
   {"agosto", {"August", "agosto", "août"}},
   {"septiembre", {"September", "setembro", "septembre"}},
   {"octubre", {"October", "outubro", "octobre"}},
   {"noviembre", {"November", "novembro", "novembre"}},
   {"diciembre", {"December", "dezembro", "décembre"}},
};

void idioma_poner(int i)
{
   sIdioma = i >= 0 && i < NUM_IDIOMAS ? i : IDIOMA_ES;
}

int idioma_actual(void)
{
   return sIdioma;
}

const char *idioma_nombre(int i)
{
   return IDIOMAS[i >= 0 && i < NUM_IDIOMAS ? i : IDIOMA_ES].nombre;
}

const char *idioma_clave(int i)
{
   return IDIOMAS[i >= 0 && i < NUM_IDIOMAS ? i : IDIOMA_ES].clave;
}

int idioma_de_clave(const char *clave)
{
   for (int i = 0; clave && i < NUM_IDIOMAS; i++) {
      if (strcmp(clave, IDIOMAS[i].clave) == 0) {
         return i;
      }
   }
   return -1;
}

const char *idioma_locale(void)
{
   return IDIOMAS[sIdioma].locale;
}

const char *T(const char *es)
{
   int i = sIdioma;
   if (i == IDIOMA_ES || !es) {
      return es;
   }
   for (unsigned k = 0; k < sizeof(TEXTOS) / sizeof(TEXTOS[0]); k++) {
      // el compilador junta los textos iguales: casi siempre basta comparar el puntero
      if (TEXTOS[k].es == es || strcmp(TEXTOS[k].es, es) == 0) {
         return TEXTOS[k].t[i - 1] ? TEXTOS[k].t[i - 1] : es;
      }
   }
   return es;
}
