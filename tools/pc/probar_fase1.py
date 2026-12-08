"""Prueba de la fase 1 de UForce en la PC: corre tools/pc/prueba_gfn.exe (gfn.c y red.c de la consola tal cual)
contra un NVIDIA falso local (login.nvidia.com, CloudMatch y games.geforce.com/graphql) en varios casos, y revisa
lo que la app manda y lo que muestra. No se conecta a nada fuera de 127.0.0.1.

  python -I tools/pc/probar_fase1.py        (antes: bash tools/pc/build.sh)
"""
import base64
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

AQUI = os.path.dirname(os.path.abspath(__file__))
EXE = os.path.join(AQUI, "prueba_gfn.exe")
# prueba_gfn.exe usa la libcurl de MSYS2 UCRT64 (libcurl-4.dll y lo que pide)
UCRT64 = r"C:\msys64\ucrt64\bin"

CLIENT_ID = "q61ddeJrVt7O90Nl-P-N7I36yctih4Ml6FyXLrb6j-U"
IDP_ID = "PDiAhv2kJTFeQ7WOPqiQ2tRZ7lGhR2X11dXvM4TZSxg"
SCOPE = "openid consent email tk_client age"
SUB = "sub-prueba-123"
GRANT_DC = "urn:ietf:params:oauth:grant-type:device_code"
GRANT_CT = "urn:ietf:params:oauth:grant-type:client_token"


def jwt(claims):
    b = lambda d: base64.urlsafe_b64encode(json.dumps(d).encode()).rstrip(b"=").decode()
    return b({"alg": "RS256", "typ": "JWT"}) + "." + b(claims) + ".firma-falsa"


def var(id_, tienda, jugado=None):
    return {"id": id_, "appStore": tienda, "gfn": {"library": {"lastPlayedDate": jugado}}}


IMG = "https://img.nvidiagrid.net/apps/{0}/ZZ/GAME_BOX_ART_01_{0}.jpg"
PAGINA1 = [
    {"id": "a1", "title": "Cyberpunk 2077",
     "variants": [var("100013311", "STEAM"), var("100029111", "EPIC", "2026-12-01T10:00:00.000Z")],
     "images": {"GAME_BOX_ART": [IMG.format(100013311)], "KEY_IMAGE": None, "KEY_ART": None}},
    {"id": "a2", "title": "fortnite", "variants": [var("100013111", "EPIC")],
     "images": {"GAME_BOX_ART": IMG.format(100013111)}},
    {"id": "a3", "title": "Juego Raro", "variants": [var("STEAM-XYZ", "STEAM")], "images": {}},
    {"id": "a4", "title": "Rocket League", "variants": [var(100045678, "EPIC")],
     "images": {"GAME_BOX_ART": [], "KEY_IMAGE": "https://img.nvidiagrid.net/apps/100045678/ZZ/KEY_IMAGE_01.jpg"}},
]
PAGINA2 = [
    {"id": "a5", "title": "Hades", "variants": [var("100020011", "STEAM", "2026-11-30T10:00:00.000Z")],
     "images": None},
    {"id": "a6", "title": "Baldur's Gate 3",
     "variants": [var("100031111", "STEAM"), var("GOG-ABC", "GOG"), var("100031112", "GOG")],
     "images": {"GAME_BOX_ART": [IMG.format(100031111), IMG.format(1)]}},
]


class Estado:
    """Lo que vio el servidor falso en una corrida."""

    def __init__(self, caso):
        self.caso = caso
        self.lock = threading.Lock()
        self.peticiones = []      # (metodo, ruta, cabeceras, cuerpo)
        self.autorizar = []       # formularios de /device/authorize
        self.sondeos = []         # (tiempo, device_code)
        self.concesiones = []     # grant_type de cada /token que no es sondeo
        self.secretos = []        # todo lo que no debe salir en el registro
        self.n = 0
        self.dc = None
        self.sondeos_dc = 0
        self.at = self.idt = None
        self.problemas = []       # lo que el servidor encontro mal en lo que mando la app

    def nuevo(self, prefijo):
        self.n += 1
        s = f"{prefijo}-{self.n}-secreto-{os.urandom(4).hex()}"
        self.secretos.append(s)
        return s

    def tokens(self):
        nombre = {} if self.caso.get("sin_nombre") else {"preferred_username": "Jugador Prueba"}
        claims = dict(sub=SUB, email="jugador.x@ejemplo.com", jti=os.urandom(4).hex(), **nombre)
        self.at = jwt(dict(claims, tipo="acceso"))
        self.idt = jwt(dict(claims, tipo="id"))
        self.secretos += [self.at, self.idt]
        self.rt = self.nuevo("RT")
        return {"access_token": self.at, "id_token": self.idt, "refresh_token": self.rt, "token_type": "Bearer",
                "expires_in": 86400}


ESTADO = None
CT_VALIDO = {}  # client_token -> sub (sobrevive entre corridas: es la sesion guardada en la SD)
RT_VALIDO = set()


class Falso(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *a):
        pass

    def responder(self, codigo, datos):
        cuerpo = json.dumps(datos).encode()
        self.send_response(codigo)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(cuerpo)))
        self.end_headers()
        self.wfile.write(cuerpo)

    def mal(self, que):
        ESTADO.problemas.append(f"{self.command} {self.path}: {que}")

    def do_GET(self):
        self.atender(b"")

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        self.atender(self.rfile.read(n))

    def atender(self, cuerpo):
        e = ESTADO
        with e.lock:
            e.peticiones.append((self.command, self.path, dict(self.headers), cuerpo))
            ruta = self.path.split("?")[0]
            if len(self.headers.get_all("User-Agent") or []) != 1:
                self.mal("User-Agent repetido o sin User-Agent")
            if ruta.startswith("/login/"):
                if "Steam Deck" not in (self.headers.get("User-Agent") or ""):
                    self.mal("el login no va con el User-Agent de la Steam Deck")
                if self.headers.get("Origin") != "https://play.geforcenow.com":
                    self.mal("Origin")
            form = {k: v[0] for k, v in urllib.parse.parse_qs(cuerpo.decode()).items()}
            if ruta == "/login/device/authorize":
                return self.autorizar(e, form)
            if ruta == "/login/token":
                return self.token(e, form)
            if ruta == "/login/client_token":
                if self.headers.get("Authorization") != f"Bearer {e.at}":
                    self.mal("client_token sin el access_token")
                    return self.responder(401, {"error": "invalid_token"})
                ct = e.nuevo("CT")
                CT_VALIDO[ct] = SUB
                return self.responder(200, {"client_token": ct, "expires_in": 7776000})
            if ruta == "/cloudmatch/v2/serverInfo":
                if self.headers.get("Authorization") != f"GFNJWT {e.idt}":
                    self.mal("serverInfo sin GFNJWT id_token")
                if e.caso.get("sin_zona"):
                    return self.responder(500, {"requestStatus": {"statusCode": 2}})
                return self.responder(200, {"requestStatus": {"statusCode": 1, "serverId": "NP-DAL-06"},
                                            "metaData": []})
            if ruta == "/graphql":
                return self.grafo(e, cuerpo)
            self.mal("ruta desconocida")
            return self.responder(404, {"error": "no existe"})

    def autorizar(self, e, f):
        e.autorizar.append(f)
        quiero = {"client_id": CLIENT_ID, "scope": SCOPE, "display_name": "UForce", "idp_id": IDP_ID}
        for k, v in quiero.items():
            if f.get(k) != v:
                self.mal(f"authorize: {k}={f.get(k)!r}")
        if not re.fullmatch(r"[0-9a-f]{32}", f.get("device_id", "")):
            self.mal(f"device_id raro: {f.get('device_id')!r}")
        if self.headers.get("x-device-id") != f.get("device_id"):
            self.mal("x-device-id distinto del device_id")
        for k, v in {"nv-device-os": "STEAMOS", "nv-device-type": "CONSOLE", "nv-client-id": CLIENT_ID}.items():
            if self.headers.get(k) != v:
                self.mal(f"authorize: cabecera {k}={self.headers.get(k)!r}")
        e.dc = e.nuevo("DC")
        e.sondeos_dc = 0
        codigo = f"WXYZ-{len(e.autorizar):04d}"
        r = {"device_code": e.dc, "user_code": codigo, "verification_uri": "https://login.nvidia.com/device",
             "expires_in": 600, "interval": 1}
        if not e.caso.get("sin_enlace"):
            r["verification_uri_complete"] = f"https://login.nvidia.com/device?user_code={codigo}"
        return self.responder(200, r)

    def token(self, e, f):
        g = f.get("grant_type")
        if f.get("client_id") != CLIENT_ID:
            self.mal(f"token sin client_id ({g})")
        if g == GRANT_DC:
            e.sondeos.append((time.monotonic(), f.get("device_code")))
            if f.get("device_code") != e.dc:
                self.mal("sondeo con otro device_code")
            e.sondeos_dc += 1
            guion = e.caso.get("sondeos", ["authorization_pending", "authorization_pending"])
            if len(e.autorizar) == 1 and e.caso.get("primer_codigo"):
                guion = e.caso["primer_codigo"]
            if e.sondeos_dc <= len(guion):
                return self.responder(400, {"error": guion[e.sondeos_dc - 1],
                                            "error_description": "falso"})
            t = e.tokens()
            RT_VALIDO.add(e.rt)
            return self.responder(200, t)
        e.concesiones.append(g)
        if g == GRANT_CT:
            ok = CT_VALIDO.get(f.get("client_token")) == f.get("sub") == SUB and not e.caso.get("renovacion_falla")
        elif g == "refresh_token":
            ok = f.get("refresh_token") in RT_VALIDO and not e.caso.get("renovacion_falla")
        else:
            self.mal(f"grant_type desconocido {g!r}")
            ok = False
        if not ok:
            return self.responder(400, {"error": "invalid_grant", "error_description": "falso"})
        t = e.tokens()
        RT_VALIDO.add(e.rt)
        return self.responder(200, t)

    def grafo(self, e, cuerpo):
        if self.headers.get("Authorization") != f"GFNJWT {e.idt}":
            self.mal("graphql sin GFNJWT id_token")
        try:
            q = json.loads(cuerpo)
            v = q["variables"]
        except Exception as x:  # noqa: BLE001
            self.mal(f"graphql: cuerpo no es JSON ({x})")
            return self.responder(400, {"errors": [{"message": "json"}]})
        e.grafos = getattr(e, "grafos", []) + [v]
        if "apps(" not in q.get("query", "") or "lastPlayedDate" not in q["query"]:
            self.mal("graphql: consulta rara")
        quiero_vpc = "GFN-PC" if e.caso.get("sin_zona") else "NP-DAL-06"
        if v.get("vpcId") != quiero_vpc or v.get("locale") != "en_US" or v.get("fetchCount") != 200:
            self.mal(f"graphql: variables {v}")
        if v.get("filters") != {"variants": {"gfn": {"library": {"status": {"notEquals": "NOT_OWNED"}}}}}:
            self.mal(f"graphql: filtro {v.get('filters')}")
        if e.caso.get("grafo_error"):
            return self.responder(200, {"errors": [{"message": "Validation error of type FieldUndefined"}],
                                        "data": None})
        if e.caso.get("vacia"):
            items, mas, cursor = [], False, None
        elif v.get("cursor") == "":
            items, mas, cursor = PAGINA1, True, "PAGINA2"
        elif v.get("cursor") == "PAGINA2":
            items, mas, cursor = PAGINA2, False, "FIN"
        else:
            self.mal(f"graphql: cursor {v.get('cursor')!r}")
            items, mas, cursor = [], False, None
        return self.responder(200, {"data": {"apps": {"items": items, "pageInfo": {
            "hasNextPage": mas, "endCursor": cursor, "totalCount": 0 if e.caso.get("vacia") else 6}}}})


# ---------------------------------------------------------------- casos

BIBLIOTECA = [
    "JUEGO Baldur's Gate 3 | https://img.nvidiagrid.net/apps/100031111/ZZ/GAME_BOX_ART_01_100031111.jpg | "
    "elegida 0 | STEAM 100031111 (Steam) | GOG 100031112 (GOG)",
    "JUEGO Cyberpunk 2077 | https://img.nvidiagrid.net/apps/100013311/ZZ/GAME_BOX_ART_01_100013311.jpg | "
    "elegida 1 | STEAM 100013311 (Steam) | EPIC 100029111 (Epic Games Store) jugado",
    "JUEGO fortnite | https://img.nvidiagrid.net/apps/100013111/ZZ/GAME_BOX_ART_01_100013111.jpg | elegida 0 | "
    "EPIC 100013111 (Epic Games Store)",
    "JUEGO Hades |  | elegida 0 | STEAM 100020011 (Steam) jugado",
    "JUEGO Rocket League | https://img.nvidiagrid.net/apps/100045678/ZZ/KEY_IMAGE_01.jpg | elegida 0 | "
    "EPIC 100045678 (Epic Games Store)",
]

TOTAL = [0, 0]


def revisar(nombre, ok, detalle=""):
    TOTAL[1] += 1
    TOTAL[0] += bool(ok)
    print(f"  [{'ok' if ok else 'MAL'}] {nombre}" + (f"  ({detalle})" if detalle and not ok else ""))


def correr(base, carpeta, caso, *args):
    global ESTADO
    ESTADO = Estado(caso)
    t0 = time.monotonic()
    entorno = dict(os.environ, PATH=UCRT64 + os.pathsep + os.environ.get("PATH", ""))
    p = subprocess.run([EXE, base, carpeta, *args], capture_output=True, timeout=120, env=entorno)
    dur = time.monotonic() - t0
    out = p.stdout.decode("utf-8", "replace")
    err = p.stderr.decode("utf-8", "replace")
    return p.returncode, out, err, ESTADO, dur


def lineas(out, prefijo):
    return [l for l in out.splitlines() if l.startswith(prefijo)]


def cuenta(carpeta):
    try:
        with open(os.path.join(carpeta, "cuenta.json"), encoding="utf-8") as f:
            return json.load(f)
    except OSError:
        return None


def comunes(rc, out, err, e, quiero_rc=0):
    revisar(f"termina con {quiero_rc} y el hilo de red se cierra",
            rc == quiero_rc and re.search(r"^FIN \d+ \(hilo terminado\)", out, re.M), f"rc={rc} {out[-200:]!r}")
    revisar("el servidor falso no vio nada raro", not e.problemas, "; ".join(e.problemas[:4]))
    fuga = [s[:12] for s in e.secretos if s in out or s in err]
    revisar("ningun token ni device_code en el registro", not fuga, str(fuga))


def biblioteca_ok(out, servidor="NP-DAL-06", cuenta_="Jugador Prueba"):
    listo = lineas(out, "ESTADO LISTO")
    revisar(f"LISTO con 5 juegos, cuenta '{cuenta_}', servidor {servidor}",
            listo and listo[-1] == f"ESTADO LISTO | 5 juegos | cuenta {cuenta_} | servidor {servidor}", str(listo))
    juegos = lineas(out, "JUEGO")[-5:]
    revisar("biblioteca: orden, tiendas, ids, jugados y caratulas", juegos == BIBLIOTECA,
            "\n      " + "\n      ".join(juegos))


def main():
    if not os.path.exists(EXE):
        print("falta prueba_gfn.exe: corre antes  bash tools/pc/build.sh")
        return 1
    srv = ThreadingHTTPServer(("127.0.0.1", 0), Falso)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{srv.server_address[1]}"
    tmp = tempfile.mkdtemp(prefix="uforce_fase1_")
    sd = os.path.join(tmp, "sd")
    try:
        print("1. primera vez: codigo (2 veces 'pendiente'), credencial larga, servidor y biblioteca")
        rc, out, err, e, _ = correr(base, sd, {})
        comunes(rc, out, err, e)
        cod = lineas(out, "ESTADO CODIGO")
        revisar("muestra el codigo, la pagina corta y el enlace para el QR",
                cod == ["ESTADO CODIGO | WXYZ-0001 | login.nvidia.com/device | "
                        "https://login.nvidia.com/device?user_code=WXYZ-0001 | 600 s"], str(cod))
        # (los pasos cambian mas rapido que lo que la prueba mira el estado: se revisan en el registro)
        pasos = re.findall(r"gfn: ([A-Z][^\r\n]*\.\.\.)\r?$", err, re.M)
        revisar("pasos: codigo, servidor, juegos", pasos == ["Pidiendo un código para iniciar sesión...",
                                                             "Buscando tu servidor de GeForce NOW...",
                                                             "Buscando tus juegos..."], str(pasos))
        revisar("3 sondeos con 1 s de intervalo", len(e.sondeos) == 3
                and all(0.8 < b[0] - a[0] < 2.5 for a, b in zip(e.sondeos, e.sondeos[1:])), str(len(e.sondeos)))
        revisar("pide la credencial larga una vez", sum(1 for p in e.peticiones if p[1] == "/login/client_token") == 1)
        revisar("biblioteca en 2 paginas", len(getattr(e, "grafos", [])) == 2)
        biblioteca_ok(out)
        c1 = cuenta(sd)
        revisar("cuenta.json: device_id del authorize, refresh_token, client_token y sub",
                c1 and c1["device_id"] == e.autorizar[0]["device_id"] and c1["refresh_token"] == e.rt
                and c1["client_token"] in CT_VALIDO and c1["sub"] == SUB, str(c1 and list(c1)))
        revisar("cuenta.json sin .tmp de sobra", os.path.isdir(sd) and sorted(os.listdir(sd)) == ["cuenta.json"])

        print("2. segunda vez: renueva con la credencial larga, sin codigo")
        rc, out, err, e, _ = correr(base, sd, {})
        comunes(rc, out, err, e)
        revisar("sin pedir codigo", not e.autorizar and not lineas(out, "ESTADO CODIGO"))
        revisar("renueva con el grant client_token", e.concesiones == [GRANT_CT], str(e.concesiones))
        revisar("paso 'Renovando tu sesión...'", "gfn: Renovando tu sesión..." in err)
        biblioteca_ok(out)
        c2 = cuenta(sd)
        revisar("mismo device_id y refresh_token nuevo guardado",
                c2 and c2["device_id"] == c1["device_id"] and c2["refresh_token"] == e.rt)

        print("3. cerrar sesion: borra los tokens, guarda el device_id y pide codigo otra vez")
        rc, out, err, e, _ = correr(base, sd, {}, "cerrar")
        comunes(rc, out, err, e)
        revisar("biblioteca, cerrar, codigo, biblioteca", len(lineas(out, "ESTADO LISTO")) == 2
                and "CERRANDO SESION" in out and len(e.autorizar) == 1, str(len(lineas(out, "ESTADO LISTO"))))
        c3 = cuenta(sd)
        revisar("el codigo nuevo usa el mismo device_id", e.autorizar and e.autorizar[0]["device_id"] == c1["device_id"]
                and c3["device_id"] == c1["device_id"])
        revisar("cuenta.json con la sesion nueva", c3["refresh_token"] == e.rt and c3["client_token"] in CT_VALIDO)

        print("4. la sesion guardada ya no sirve: prueba client_token y refresh_token, luego codigo")
        rc, out, err, e, _ = correr(base, sd, {"renovacion_falla": True})
        comunes(rc, out, err, e)
        revisar("intenta client_token y despues refresh_token", e.concesiones == [GRANT_CT, "refresh_token"],
                str(e.concesiones))
        revisar("y luego pide codigo", len(e.autorizar) == 1 and lineas(out, "ESTADO CODIGO"))
        biblioteca_ok(out)

        print("5. en la pagina se niega el permiso")
        sd5 = os.path.join(tmp, "sd5")
        rc, out, err, e, _ = correr(base, sd5, {"sondeos": ["access_denied"]})
        comunes(rc, out, err, e, 2)
        revisar("error 'Se canceló el inicio de sesión'",
                lineas(out, "ESTADO ERROR") == ["ESTADO ERROR | Se canceló el inicio de sesión | En la página se "
                                                 "eligió no dar permiso. Presiona A para intentar de nuevo."],
                str(lineas(out, "ESTADO ERROR")))

        print("6. el codigo vence: pide otro y sigue")
        sd6 = os.path.join(tmp, "sd6")
        rc, out, err, e, _ = correr(base, sd6, {"primer_codigo": ["expired_token"], "sondeos": []})
        comunes(rc, out, err, e)
        cods = [l.split(" | ")[1] for l in lineas(out, "ESTADO CODIGO")]
        revisar("dos codigos, el segundo nuevo", cods == ["WXYZ-0001", "WXYZ-0002"], str(cods))
        biblioteca_ok(out)

        print("7. NVIDIA pide ir mas lento (slow_down): +5 s entre sondeos")
        sd7 = os.path.join(tmp, "sd7")
        rc, out, err, e, _ = correr(base, sd7, {"sondeos": ["authorization_pending", "slow_down"]})
        comunes(rc, out, err, e)
        t = [s[0] for s in e.sondeos]
        revisar("el sondeo despues del slow_down espera ~6 s", len(t) == 3 and 5.5 < t[2] - t[1] < 8,
                f"{[round(b - a, 1) for a, b in zip(t, t[1:])]}")

        print("8. la biblioteca responde con un error de GraphQL")
        sd8 = os.path.join(tmp, "sd8")
        rc, out, err, e, _ = correr(base, sd8, {"grafo_error": True, "sondeos": []})
        comunes(rc, out, err, e, 2)
        revisar("error con el mensaje de GraphQL", lineas(out, "ESTADO ERROR") == [
            "ESTADO ERROR | No se pudo leer tu biblioteca de juegos | GraphQL: Validation error of type "
            "FieldUndefined"], str(lineas(out, "ESTADO ERROR")))

        print("9. en ingles, sin zona (serverInfo falla: GFN-PC) y sin enlace completo para el QR")
        sd9 = os.path.join(tmp, "sd9")
        rc, out, err, e, _ = correr(base, sd9, {"sin_zona": True, "sin_enlace": True, "sondeos": []}, "en")
        comunes(rc, out, err, e)
        revisar("codigo sin enlace", lineas(out, "ESTADO CODIGO") == [
            "ESTADO CODIGO | WXYZ-0001 | login.nvidia.com/device |  | 600 s"], str(lineas(out, "ESTADO CODIGO")))
        biblioteca_ok(out, servidor="GFN-PC")

        print("10. el token no trae nombre: la cuenta sale del correo (sin el dominio)")
        sd10 = os.path.join(tmp, "sd10")
        rc, out, err, e, _ = correr(base, sd10, {"sin_nombre": True, "sondeos": []})
        comunes(rc, out, err, e)
        biblioteca_ok(out, cuenta_="jugador.x")
        revisar("el correo no sale en el registro", "ejemplo.com" not in err and "ejemplo.com" not in out)

        print("11. biblioteca vacia")
        sd11 = os.path.join(tmp, "sd11")
        rc, out, err, e, _ = correr(base, sd11, {"vacia": True, "sondeos": []})
        comunes(rc, out, err, e)
        revisar("LISTO con 0 juegos", lineas(out, "ESTADO LISTO") == [
            "ESTADO LISTO | 0 juegos | cuenta Jugador Prueba | servidor NP-DAL-06"], str(lineas(out, "ESTADO LISTO")))

        print("12. sin servidor (nadie escucha en el puerto)")
        sd12 = os.path.join(tmp, "sd12")
        rc, out, err, e, _ = correr("http://127.0.0.1:9", sd12, {})
        revisar("termina con error y el hilo se cierra", rc == 2 and "(hilo terminado)" in out, out[-200:])
        er = lineas(out, "ESTADO ERROR")
        revisar("error 'No se pudo pedir el código de inicio de sesión' / sin respuesta",
                er and er[0].startswith("ESTADO ERROR | No se pudo pedir el código de inicio de sesión | Sin "
                                        "respuesta del servidor: "), str(er))

        print("13. sin servidor, en ingles: el error sale traducido")
        rc, out, err, e, _ = correr("http://127.0.0.1:9", os.path.join(tmp, "sd13"), {}, "en")
        er = lineas(out, "ESTADO ERROR")
        revisar("'Could not request the sign-in code' / 'No answer from the server: '",
                er and er[0].startswith("ESTADO ERROR | Could not request the sign-in code | No answer from the "
                                        "server: "), str(er))
    finally:
        srv.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)

    print()
    print(f"RESULTADO: {TOTAL[0]}/{TOTAL[1]}" + ("  TODO BIEN" if TOTAL[0] == TOTAL[1] else "  HAY FALLOS"))
    return 0 if TOTAL[0] == TOTAL[1] else 1


if __name__ == "__main__":
    sys.exit(main())
