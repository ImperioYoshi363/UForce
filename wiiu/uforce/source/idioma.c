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
   {"ID %s", {"ID %s", "ID %s", "ID %s"}},
   {"En el juego, el GamePad y los controles Pro son un mando de Xbox: el botón de abajo (B) es la A de Xbox. "
    "Mantén - y + para salir.",
    {"In the game, the GamePad and Pro Controllers are an Xbox controller: the bottom button (B) is Xbox A. Hold - "
     "and + to leave.",
     "No jogo, o GamePad e os controles Pro são um controle de Xbox: o botão de baixo (B) é o A do Xbox. Segure - e "
     "+ para sair.",
     "En jeu, le GamePad et les manettes Pro sont une manette Xbox : le bouton du bas (B) est le A de la Xbox. "
     "Maintiens - et + pour quitter."}},
   {"El decodificador de video de la consola no abrió (ver el registro)",
    {"The console's video decoder did not open (see the log)",
     "O decodificador de vídeo do console não abriu (veja o registro)",
     "Le décodeur vidéo de la console ne s'est pas ouvert (voir le journal)"}},

   // ---- main.c: la partida
   {"Tu lugar en la fila: %d", {"Your place in the queue: %d", "Sua posição na fila: %d",
                                "Ta place dans la file : %d"}},
   {"Servidor del juego: %s", {"Game server: %s", "Servidor do jogo: %s", "Serveur du jeu : %s"}},
   {"Con la cuenta gratis puede haber fila y un anuncio antes de jugar.",
    {"With the free account there may be a queue and an ad before playing.",
     "Com a conta gratuita pode haver fila e um anúncio antes de jogar.",
     "Avec le compte gratuit, il peut y avoir une file et une pub avant de jouer."}},
   {"Presiona A para volver a la lista",
    {"Press A to go back to the list", "Pressione A para voltar à lista", "Appuie sur A pour revenir à la liste"}},
   {"Conectando el video...", {"Connecting the video...", "Conectando o vídeo...", "Connexion de la vidéo..."}},
   {"Saliendo del juego...", {"Leaving the game...", "Saindo do jogo...", "Sortie du jeu..."}},
   {"Mantén - y + para salir del juego",
    {"Hold - and + to leave the game", "Segure - e + para sair do jogo", "Maintiens - et + pour quitter le jeu"}},
   {"La pantalla táctil es un ratón: toca para el clic, deja el dedo quieto para el clic derecho",
    {"The touch screen is a mouse: tap to click, hold your finger still to right-click",
     "A tela de toque é um mouse: toque para clicar, deixe o dedo parado para o clique direito",
     "L'écran tactile est une souris : touche pour cliquer, laisse le doigt immobile pour le clic droit"}},
   {"Teclado", {"Keyboard", "Teclado", "Clavier"}},
   {"Números", {"Stats", "Números", "Stats"}},
   {"Mayús", {"Shift", "Shift", "Maj"}},
   {"Cerrar", {"Close", "Fechar", "Fermer"}},
   {"Teclado: B borra · X espacio · Y mayúsculas · + Enter · - cierra",
    {"Keyboard: B deletes · X space · Y shift · + Enter · - closes",
     "Teclado: B apaga · X espaço · Y maiúsculas · + Enter · - fecha",
     "Clavier : B efface · X espace · Y majuscules · + Entrée · - ferme"}},
   {"B: cancelar", {"B: cancel", "B: cancelar", "B : annuler"}},
   {"A: volver", {"A: back", "A: voltar", "A : retour"}},

   // ---- partida.c y stream.c: pasos y errores de la partida
   {"Pidiendo un servidor a GeForce NOW...",
    {"Asking GeForce NOW for a server...", "Pedindo um servidor ao GeForce NOW...",
     "Demande d'un serveur à GeForce NOW..."}},
   {"En la fila...", {"In the queue...", "Na fila...", "Dans la file..."}},
   {"Preparando el servidor...", {"Preparing the server...", "Preparando o servidor...", "Préparation du serveur..."}},
   {"El juego se está actualizando en el servidor...",
    {"The game is updating on the server...", "O jogo está sendo atualizado no servidor...",
     "Le jeu est en cours de mise à jour sur le serveur..."}},
   {"Conectando con el servidor del juego...",
    {"Connecting to the game server...", "Conectando ao servidor do jogo...", "Connexion au serveur du jeu..."}},
   {"Esperando la oferta de video...",
    {"Waiting for the video offer...", "Esperando a oferta de vídeo...", "En attente de l'offre vidéo..."}},
   {"Cerrando la partida...", {"Closing the game session...", "Fechando a partida...", "Fermeture de la partie..."}},
   {"No se pudo pedir un servidor",
    {"Could not request a server", "Não foi possível pedir um servidor", "Impossible de demander un serveur"}},
   {"GeForce NOW no dio un servidor",
    {"GeForce NOW did not give a server", "O GeForce NOW não deu um servidor", "GeForce NOW n'a pas donné de serveur"}},
   {"GeForce NOW cerró la sesión",
    {"GeForce NOW closed the session", "O GeForce NOW fechou a sessão", "GeForce NOW a fermé la session"}},
   {"No se pudo conectar con el servidor del juego",
    {"Could not connect to the game server", "Não foi possível conectar ao servidor do jogo",
     "Impossible de se connecter au serveur du jeu"}},
   {"El servidor no mandó la oferta de video",
    {"The server did not send the video offer", "O servidor não mandou a oferta de vídeo",
     "Le serveur n'a pas envoyé l'offre vidéo"}},
   {"No se pudo preparar la conexión de video",
    {"Could not prepare the video connection", "Não foi possível preparar a conexão de vídeo",
     "Impossible de préparer la connexion vidéo"}},
   {"No se pudo empezar la transmisión",
    {"Could not start the stream", "Não foi possível iniciar a transmissão", "Impossible de démarrer le flux"}},
   {"No se pudo conectar el video",
    {"Could not connect the video", "Não foi possível conectar o vídeo", "Impossible de connecter la vidéo"}},
   {"Terminó la partida", {"The game session ended", "A partida terminou", "La partie est terminée"}},
   {"No hay sesión de GeForce NOW",
    {"There is no GeForce NOW session", "Não há sessão do GeForce NOW", "Il n'y a pas de session GeForce NOW"}},
   {"Presiona A para volver y actualiza la lista en Opciones (+).",
    {"Press A to go back and refresh the list in Options (+).",
     "Pressione A para voltar e atualize a lista em Opções (+).",
     "Appuie sur A pour revenir et actualise la liste dans Options (+)."}},
   {"No llegó en 30 s.", {"It did not arrive within 30 s.", "Não chegou em 30 s.", "Rien reçu en 30 s."}},
   {"el servidor dijo BYE", {"the server said BYE", "o servidor disse BYE", "le serveur a dit BYE"}},
   {"No se pudo mandar la respuesta SDP.",
    {"Could not send the SDP answer.", "Não foi possível enviar a resposta SDP.",
     "Impossible d'envoyer la réponse SDP."}},
   {"No se pudo preparar el generador aleatorio.",
    {"Could not prepare the random generator.", "Não foi possível preparar o gerador aleatório.",
     "Impossible de préparer le générateur aléatoire."}},
   {"No se pudo abrir el puerto UDP de la consola o la oferta no trae video H.264 (ver el registro).",
    {"Could not open the console's UDP port, or the offer has no H.264 video (see the log).",
     "Não foi possível abrir a porta UDP do console ou a oferta não traz vídeo H.264 (veja o registro).",
     "Impossible d'ouvrir le port UDP de la console, ou l'offre ne contient pas de vidéo H.264 (voir le journal)."}},
   {"No se pudo crear el hilo de la conexión.",
    {"Could not create the connection thread.", "Não foi possível criar a thread da conexão.",
     "Impossible de créer le fil de la connexion."}},
   {"Se perdió la conexión: %s", {"The connection was lost: %s", "A conexão caiu: %s", "Connexion perdue : %s"}},
   {"El video no llegó en %d s (la conexión quedó en %s)",
    {"The video did not arrive within %d s (the connection stayed at %s)",
     "O vídeo não chegou em %d s (a conexão parou em %s)",
     "La vidéo n'est pas arrivée en %d s (la connexion est restée à %s)"}},

   // ---- partida.c y main.c: la conexion que se corta
   {"Se perdió la conexión: no llegó video en %u s.",
    {"The connection was lost: no video arrived for %u s.", "A conexão caiu: não chegou vídeo em %u s.",
     "Connexion perdue : aucune vidéo reçue pendant %u s."}},
   {"La conexión se cortó. Esperando a que vuelva...",
    {"The connection dropped. Waiting for it to come back...", "A conexão caiu. Esperando ela voltar...",
     "La connexion a été coupée. En attente de son retour..."}},
   {"Se acabó la hora de juego de la cuenta gratis.",
    {"The free account's hour of play is over.", "Acabou a hora de jogo da conta gratuita.",
     "L'heure de jeu du compte gratuit est terminée."}},
   {"GeForce NOW terminó la sesión.",
    {"GeForce NOW ended the session.", "O GeForce NOW encerrou a sessão.", "GeForce NOW a mis fin à la session."}},

   // ---- main.c: el tiempo de la sesion
   {"La sesión de GeForce NOW está por terminar",
    {"The GeForce NOW session is about to end", "A sessão do GeForce NOW está para terminar",
     "La session GeForce NOW est sur le point de se terminer"}},
   {"Quedan %d minutos de sesión", {"%d minutes of session left", "Restam %d minutos de sessão", "Il reste %d minutes de session"}},
   {"Quedan %d segundos de sesión", {"%d seconds of session left", "Restam %d segundos de sessão", "Il reste %d secondes de session"}},
   {"La sesión termina en %d s", {"The session ends in %d s", "A sessão termina em %d s", "La session se termine dans %d s"}},
   {"GeForce NOW no ve actividad: mueve el control para no perder la sesión",
    {"GeForce NOW sees no activity: move the controller to keep the session",
     "O GeForce NOW não vê atividade: mexa o controle para não perder a sessão",
     "GeForce NOW ne détecte aucune activité : bouge la manette pour garder la session"}},

   // ---- main.c: los numeros encima del video (boton Numeros del GamePad)
   {"%.0f fps   decodificar %.1f ms (máx %.1f)   errores %u",
    {"%.0f fps   decode %.1f ms (max %.1f)   errors %u", "%.0f fps   decodificar %.1f ms (máx %.1f)   erros %u",
     "%.0f i/s   décodage %.1f ms (max %.1f)   erreurs %u"}},
   {"%.1f Mbps   paquetes %u   tirados %u   NACK %u (recuperados %u)",
    {"%.1f Mbps   packets %u   dropped %u   NACK %u (recovered %u)",
     "%.1f Mbps   pacotes %u   perdidos %u   NACK %u (recuperados %u)",
     "%.1f Mbit/s   paquets %u   perdus %u   NACK %u (récupérés %u)"}},
   {"RTX %u (relleno %u)   transport-cc %u   PLI %u",
    {"RTX %u (padding %u)   transport-cc %u   PLI %u", "RTX %u (enchimento %u)   transport-cc %u   PLI %u",
     "RTX %u (bourrage %u)   transport-cc %u   PLI %u"}},
   {"ida y vuelta %u ms   cola %u   desbordes %u",
    {"round trip %u ms   queue %u   overflows %u", "ida e volta %u ms   fila %u   estouros %u",
     "aller-retour %u ms   file %u   débordements %u"}},
   {"audio %s   paquetes %u   perdidos %u   colchón %u ms",
    {"audio %s   packets %u   lost %u   buffer %u ms", "áudio %s   pacotes %u   perdidos %u   buffer %u ms",
     "audio %s   paquets %u   perdus %u   tampon %u ms"}},
   {"tocando", {"playing", "tocando", "en lecture"}},
   {"callado", {"silent", "mudo", "muet"}},
   {"control v%d   informes %u (esperaron %u)   vibraciones %u",
    {"controller v%d   reports %u (waited %u)   rumbles %u",
     "controle v%d   relatórios %u (esperaram %u)   vibrações %u",
     "manette v%d   rapports %u (en attente %u)   vibrations %u"}},
   {"teclas %u   clics %u   movimientos del ratón %u",
    {"keys %u   clicks %u   mouse moves %u", "teclas %u   cliques %u   movimentos do mouse %u",
     "touches %u   clics %u   mouvements de souris %u"}},
   {"sesión %u:%02u:%02u", {"session %u:%02u:%02u", "sessão %u:%02u:%02u", "session %u:%02u:%02u"}},
   {"   quedan %u:%02u:%02u%s", {"   left %u:%02u:%02u%s", "   restam %u:%02u:%02u%s", "   reste %u:%02u:%02u%s"}},
   {" (aviso de GeForce NOW)", {" (GeForce NOW notice)", " (aviso do GeForce NOW)", " (avis de GeForce NOW)"}},
   {" (cuenta gratis)", {" (free account)", " (conta gratuita)", " (compte gratuit)"}},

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
