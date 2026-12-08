"""gfn_restest: fase 0 de UForce (GeForce NOW en la Wii U). ¿Qué video manda GeForce NOW y lo puede decodificar la
consola?

Un cliente mínimo de GeForce NOW para la PC. El protocolo se tomó de OpenNOW-Vita (MPL-2.0,
https://github.com/OpenCloudGaming/OpenNOW-vita) y de Kasumi (GPL-3.0, https://github.com/p0mpurin/Kasumi); el
código es propio. Inicia sesión con un código, abre una sesión de juego, recibe el video por WebRTC, anota lo que
manda NVIDIA (tamaño, cuadros por segundo, kbps) y guarda el H.264 tal como llega, para probarlo en la Wii U con el
reproductor de la fase 1 de GreenU (greenu_reproductor.wuhb). No muestra la imagen; el juego solo corre.

  python gfn_restest.py login                            # abre la página que imprime y escribe el código
  python gfn_restest.py juegos [--buscar fortnite] [--todos]
  python gfn_restest.py test --app ID [--preset 720p60] [--segundos 60] [--remb]
                                                         # --remb: pedir cada segundo el tope del preset
  python gfn_restest.py sesiones [--cerrar]              # sesiones abiertas en tu cuenta (y cerrarlas)
  python gfn_restest.py analizar ARCHIVO.h264 [--fps 60] # perfil, nivel, tamaño, cortes, cuadros clave

Necesita: pip install aiortc (el mismo que xcloud_restest.py de GreenU).
La sesión de NVIDIA se guarda en %LOCALAPPDATA%\\uforce\\gfn_token.json (fuera del proyecto).
Lo capturado queda en wup-UForce/videos/.
Prueba sin NVIDIA (servidores falsos):  python probar_local.py
"""
import argparse, asyncio, base64, hashlib, json, os, random, re, ssl, struct, sys, threading, time, \
    urllib.error, urllib.parse, urllib.request, uuid

STORE = os.path.join(os.environ.get("LOCALAPPDATA", os.path.expanduser("~")), "uforce")
# GFN_TOKEN_FILE / GFN_CLOUDMATCH / GFN_SIN_STUN: solo para la prueba local contra servidores falsos
TOKEN_FILE = os.environ.get("GFN_TOKEN_FILE") or os.path.join(STORE, "gfn_token.json")
OUT_DIR = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "videos"))

# Inicio de sesión con código (RFC 8628). El cliente OAuth de la Steam Deck es el único que se ha visto aceptar el
# "device code"; OpenNOW-Vita y Kasumi usan el mismo.
LOGIN = "https://login.nvidia.com"
LOGIN_CLIENT_ID = "q61ddeJrVt7O90Nl-P-N7I36yctih4Ml6FyXLrb6j-U"
LOGIN_IDP_ID = "PDiAhv2kJTFeQ7WOPqiQ2tRZ7lGhR2X11dXvM4TZSxg"   # NVIDIA (no un socio de la Alianza GFN)
LOGIN_SCOPE = "openid consent email tk_client age"
LOGIN_NAME = "UForce"   # el nombre del dispositivo que muestra la página de NVIDIA al escribir el código
LOGIN_UA = ("Mozilla/5.0 (X11; Linux x86_64; Steam Deck) AppleWebKit/537.36 (KHTML, like Gecko) "
            "Chrome/128.0.0.0 Safari/537.36")
# Todo lo demás se presenta como el cliente web (play.geforcenow.com): desde el 2026-10-27 CloudMatch solo asigna un
# servidor WebRTC si los encabezados dicen BROWSER / WEBRTC (Kasumi, docs/SDP-OFFER-INVESTIGATION.md).
WEB_CLIENT_ID = "ec7e38d4-03af-4b58-b131-cfb0495903ab"
WEB_VERSION = "2.0.89.154"
UA = ("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) "
      "Chrome/152.0.0.0 Safari/537.36")
PLAY = "https://play.geforcenow.com"
CLOUDMATCH = os.environ.get("GFN_CLOUDMATCH") or "https://prod.cloudmatchbeta.nvidiagrid.net"
GRAPHQL = "https://games.geforce.com/graphql"
GAME_LANG = "es_MX"
CATALOG_LANG = "en_US"

# lo que se pide: tamaño y fps en CloudMatch y en el nvstSdp, kbps = tope del codificador
PRESETS = {
    "720p60": dict(w=1280, h=720, fps=60, kbps=8000),
    "720p30": dict(w=1280, h=720, fps=30, kbps=5000),
    "540p60": dict(w=960, h=544, fps=60, kbps=5000),   # 960x544 como Kasumi/OpenNOW-Vita; NVIDIA manda 960x540
    "540p30": dict(w=960, h=544, fps=30, kbps=3000),
    "480p60": dict(w=854, h=480, fps=60, kbps=4000),   # Kasumi vio que NVIDIA lo sube a 1280x720
}


# ---------------------------------------------------------------- HTTP

def http(method, url, body=None, headers=None, form=False, ua=UA, timeout=20):
    """-> (status, JSON o texto o None); status 0 = sin conexión"""
    h = {"User-Agent": ua}
    h.update(headers or {})
    data = None
    if body is not None:
        if form:
            data = urllib.parse.urlencode(body).encode()
            h.setdefault("Content-Type", "application/x-www-form-urlencoded")
        else:
            data = json.dumps(body, separators=(",", ":")).encode()
            h.setdefault("Content-Type", "application/json")
    req = urllib.request.Request(url, data=data, headers=h, method=method)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            st, raw = r.status, r.read()
    except urllib.error.HTTPError as e:
        st, raw = e.code, e.read()
    except (urllib.error.URLError, OSError) as e:
        return 0, f"sin conexión: {e}"
    if not raw:
        return st, None
    try:
        return st, json.loads(raw)
    except ValueError:
        return st, raw.decode("utf-8", "replace")


def need(st, js, what):
    if not 200 <= st < 300:
        sys.exit(f"[ERROR] {what}: HTTP {st}: {str(js)[:600]}")
    return js


# ---------------------------------------------------------------- sesión de NVIDIA

def load_tokens():
    try:
        with open(TOKEN_FILE, encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return None


def save_tokens(t):
    os.makedirs(STORE, exist_ok=True)
    with open(TOKEN_FILE, "w", encoding="utf-8") as f:
        json.dump(t, f)


def jwt_claims(tok):
    try:
        part = tok.split(".")[1]
        return json.loads(base64.urlsafe_b64decode(part + "=" * (-len(part) % 4)))
    except Exception:
        return {}


def apply_token_response(t, js):
    t["access_token"] = js["access_token"]
    # sin id_token nuevo se usa el access_token (lo mismo hace Kasumi al renovar)
    t["id_token"] = js.get("id_token")
    if js.get("refresh_token"):
        t["refresh_token"] = js["refresh_token"]
    if js.get("client_token"):
        t["client_token"] = js["client_token"]
    t["expires_at"] = time.time() + int(js.get("expires_in") or 3600)
    sub = jwt_claims(t["id_token"] or t["access_token"]).get("sub")
    if sub:
        t["sub"] = sub


def login_headers(extra=None):
    h = {"Accept": "application/json, text/plain, */*", "Origin": PLAY, "Referer": PLAY + "/"}
    h.update(extra or {})
    return h


def token_form(form):
    return http("POST", LOGIN + "/token", form, login_headers(), form=True, ua=LOGIN_UA)


def get_client_token(t):
    """La credencial larga (~90 días) que renueva el access token sin volver a pedir el código."""
    st, js = http("GET", LOGIN + "/client_token",
                  headers=login_headers({"Authorization": "Bearer " + t["access_token"]}), ua=LOGIN_UA)
    if st == 200 and isinstance(js, dict) and js.get("client_token"):
        t["client_token"] = js["client_token"]


def fresh_tokens():
    t = load_tokens()
    if not t or not t.get("access_token"):
        sys.exit("[ERROR] primero inicia sesión:  python gfn_restest.py login")
    if t.get("expires_at", 0) - time.time() > 600:
        return t
    tries = []
    if t.get("client_token") and t.get("sub"):
        tries.append({"grant_type": "urn:ietf:params:oauth:grant-type:client_token",
                      "client_token": t["client_token"], "client_id": LOGIN_CLIENT_ID, "sub": t["sub"]})
    if t.get("refresh_token"):
        tries.append({"grant_type": "refresh_token", "refresh_token": t["refresh_token"],
                      "client_id": LOGIN_CLIENT_ID})
    for form in tries:
        st, js = token_form(form)
        if st == 200 and isinstance(js, dict) and js.get("access_token"):
            apply_token_response(t, js)
            if not t.get("client_token"):
                get_client_token(t)
            save_tokens(t)
            print("[login] sesión de NVIDIA renovada")
            return t
        print(f"[login] renovación ({form['grant_type'].rsplit(':', 1)[-1]}) rechazada: HTTP {st}")
    sys.exit("[ERROR] la sesión de NVIDIA venció: vuelve a correr  python gfn_restest.py login")


def bearer(t):
    return t.get("id_token") or t["access_token"]


def cmd_login(_):
    t = load_tokens() or {}
    dev = t.get("device_id") or uuid.uuid4().hex   # el mismo x-device-id en login y CloudMatch
    hdr = login_headers({"x-device-id": dev, "nv-client-id": LOGIN_CLIENT_ID, "nv-client-streamer": "WEBRTC",
                         "nv-client-type": "BROWSER", "nv-client-platform-name": "browser",
                         "nv-browser-type": "CHROME", "nv-device-os": "STEAMOS", "nv-device-type": "CONSOLE",
                         "nv-device-model": "STEAMDECK", "nv-device-make": "VALVE"})
    st, js = http("POST", LOGIN + "/device/authorize",
                  {"client_id": LOGIN_CLIENT_ID, "scope": LOGIN_SCOPE, "device_id": dev,
                   "display_name": LOGIN_NAME, "idp_id": LOGIN_IDP_ID}, hdr, form=True, ua=LOGIN_UA)
    js = need(st, js, "device/authorize")
    url = js.get("verification_uri_complete") or js.get("verification_uri")
    print(f"\n  Abre en tu teléfono o PC:  {url}\n  y escribe el código:      {js.get('user_code')}\n")
    interval = int(js.get("interval") or 5)
    end = time.time() + int(js.get("expires_in") or 600)
    while time.time() < end:
        time.sleep(interval)
        st, r = token_form({"grant_type": "urn:ietf:params:oauth:grant-type:device_code",
                            "device_code": js["device_code"], "client_id": LOGIN_CLIENT_ID})
        if st == 200 and isinstance(r, dict) and r.get("access_token"):
            t = {"device_id": dev}
            apply_token_response(t, r)
            if not t.get("client_token"):
                get_client_token(t)
            save_tokens(t)
            print(f"[login] listo (credencial larga: {'sí' if t.get('client_token') else 'no'}). "
                  f"Guardado en {TOKEN_FILE}")
            return
        err = r.get("error") if isinstance(r, dict) else None
        if err == "authorization_pending" or st == 0 or st >= 500:
            continue
        if err == "slow_down":
            interval += 5
            continue
        sys.exit(f"[ERROR] inicio de sesión: HTTP {st}: {str(r)[:300]}")
    sys.exit("[ERROR] el código venció; corre login otra vez")


# ---------------------------------------------------------------- encabezados, catálogo, sesiones

def lcars_headers(t):
    return {"Accept": "application/json", "Authorization": "GFNJWT " + bearer(t), "nv-client-id": WEB_CLIENT_ID,
            "nv-client-type": "BROWSER", "nv-client-version": WEB_VERSION, "nv-client-streamer": "WEBRTC",
            "nv-device-os": "WINDOWS", "nv-device-type": "DESKTOP"}


def cloudmatch_headers(t, client_id):
    return {"Accept": "application/json", "Authorization": "GFNJWT " + bearer(t), "Origin": PLAY,
            "Referer": PLAY + "/", "nv-browser-type": "CHROME", "nv-client-id": client_id,
            "nv-client-streamer": "WEBRTC", "nv-client-type": "BROWSER", "nv-client-version": WEB_VERSION,
            "nv-device-make": "UNKNOWN", "nv-device-model": "UNKNOWN", "nv-device-os": "WINDOWS",
            "nv-device-type": "DESKTOP", "x-device-id": t["device_id"]}


def graphql_headers(t):
    return {"Accept": "application/json, text/plain, */*", "Origin": PLAY, "Referer": PLAY + "/",
            "Authorization": "GFNJWT " + bearer(t), "nv-client-id": WEB_CLIENT_ID, "nv-client-type": "NATIVE",
            "nv-client-version": WEB_VERSION, "nv-client-streamer": "NVIDIA-CLASSIC", "nv-device-os": "WINDOWS",
            "nv-device-type": "DESKTOP", "nv-device-make": "UNKNOWN", "nv-device-model": "UNKNOWN",
            "nv-browser-type": "CHROME"}


def vpc_id(t):
    st, js = http("GET", CLOUDMATCH + "/v2/serverInfo", headers=lcars_headers(t))
    sid = ((js or {}).get("requestStatus") or {}).get("serverId") if isinstance(js, dict) else None
    if not sid:
        print(f"[aviso] serverInfo no dio vpcId (HTTP {st}: {str(js)[:200]}); uso GFN-PC")
        return "GFN-PC"
    return sid


CATALOG_FIELDS = ("items { id title variants { id appStore gfn { library { lastPlayedDate } } } } "
                  "pageInfo { hasNextPage endCursor totalCount }")


def cmd_juegos(a):
    t = fresh_tokens()
    vpc = vpc_id(t)
    print(f"[juegos] vpcId {vpc}" + ("" if a.todos else " (solo tu biblioteca; --todos = catálogo completo)"))
    s = bool(a.buscar)
    q = ("query Q($vpcId: String!, $locale: String!, $sortString: String!, $fetchCount: Int!, $cursor: String!"
         + (", $searchString: String!" if s else "") + ", $filters: AppFilterFields!) { apps(vpcId: $vpcId, "
         "language: $locale, orderBy: $sortString, first: $fetchCount, after: $cursor"
         + (", searchQuery: $searchString" if s else "") + ", filters: $filters) { " + CATALOG_FIELDS + " } }")
    filters = {} if a.todos else {"variants": {"gfn": {"library": {"status": {"notEquals": "NOT_OWNED"}}}}}
    cursor, n, pages = "", 0, 0
    while True:
        v = {"vpcId": vpc, "locale": CATALOG_LANG, "sortString": "itemMetadata.relevance:DESC,sortName:ASC",
             "fetchCount": 200, "cursor": cursor, "filters": filters}
        if s:
            v["searchString"] = a.buscar
        st, js = http("POST", GRAPHQL, {"query": q, "variables": v}, graphql_headers(t))
        js = need(st, js, "catálogo")
        if not isinstance(js, dict) or js.get("errors"):
            sys.exit(f"[ERROR] catálogo: {str(js)[:600]}")
        apps = js["data"]["apps"]
        for it in apps.get("items") or []:
            variants = it.get("variants") or []
            ids = [f"{v.get('id')} ({v.get('appStore') or '?'})" for v in variants
                   if str(v.get("id", "")).isdigit()] or [str(it.get("id"))]
            print(f"  {it.get('title')}:  " + ",  ".join(ids))
            n += 1
        pi = apps.get("pageInfo") or {}
        pages += 1
        if not pi.get("hasNextPage") or not pi.get("endCursor") or pages >= a.paginas:
            break
        cursor = pi["endCursor"]
    print(f"\n{n} juegos. Para probar usa el número de la tienda donde tienes el juego:  test --app NÚMERO")
    if n == 0 and not a.todos:
        print("Tu biblioteca de GeForce NOW está vacía: prueba  juegos --todos --buscar fortnite")


def flex(v):
    if isinstance(v, list):
        v = v[0] if v else None
    return None if v is None else str(v)


def status_code(v):
    """CloudMatch manda el estado como número o como nombre (OpenNOW-Vita, FlexibleStatus)."""
    if isinstance(v, (int, float)):
        return int(v)
    s = str(v or "").lower()
    if s.lstrip("-").isdigit():
        return int(s)
    if s == "queued":
        return 0
    if s in ("provisioning", "initializing", "setup", "setting_up", "launching", "launching_game"):
        return 1
    if s in ("active", "ready", "paused"):
        return 2
    if s in ("streaming", "playing", "connected"):
        return 3
    if any(w in s for w in ("fail", "error", "closed", "terminated", "cancel")):
        return 4
    return -1


def describe(js):
    rs = (js or {}).get("requestStatus") or {} if isinstance(js, dict) else {}
    return (f"statusCode {rs.get('statusCode')} {rs.get('statusDescription') or rs.get('statusMessage') or ''} "
            f"unifiedErrorCode {rs.get('unifiedErrorCode')}")


def request_ok(js):
    return isinstance(js, dict) and ((js.get("requestStatus") or {}).get("statusCode") == 1)


def list_sessions(t, client_id, base=CLOUDMATCH):
    st, js = http("GET", base + "/v2/session", headers=cloudmatch_headers(t, client_id))
    if st != 200 or not isinstance(js, dict):
        print(f"[sesiones] no se pudo ver la lista: HTTP {st}: {str(js)[:200]}")
        return None
    return js.get("sessions") or []


def delete_session(t, client_id, base, sid):
    st, js = http("DELETE", f"{base}/v2/session/{sid}", headers=cloudmatch_headers(t, client_id))
    return st


def cmd_sesiones(a):
    t = fresh_tokens()
    cid = str(uuid.uuid4())
    ss = list_sessions(t, cid)
    if ss is None:
        sys.exit(1)
    if not ss:
        print("[sesiones] ninguna abierta")
    for s in ss:
        sid = flex(s.get("sessionId"))
        print(f"[sesiones] {sid}  estado {s.get('status')}  app {(s.get('sessionRequestData') or {}).get('appId')}")
        if a.cerrar and sid and status_code(s.get("status")) != 4:
            print(f"           cerrar -> HTTP {delete_session(t, cid, CLOUDMATCH, sid)}")


def session_body(app_id, device_id, p):
    w, h, fps = p["w"], p["h"], p["fps"]
    offset_s = time.altzone if time.daylight and time.localtime().tm_isdst else time.timezone
    meta = [{"key": "SubSessionId", "value": str(uuid.uuid4())},
            {"key": "wssignaling", "value": "1"},
            {"key": "GSStreamerType", "value": "WebRTC"},
            {"key": "networkType", "value": "Unknown"},
            {"key": "ClientImeSupport", "value": "0"},
            {"key": "clientPhysicalResolution",
             "value": json.dumps({"horizontalPixels": w, "verticalPixels": h}, separators=(",", ":"))},
            {"key": "surroundAudioInfo", "value": "2"}]
    return {"sessionRequestData": {
        "appId": str(app_id), "internalTitle": None, "availableSupportedControllers": [],
        "networkTestSessionId": None, "parentSessionId": None, "clientIdentification": "GFN-PC",
        "deviceHashId": device_id, "clientVersion": "30.0", "sdkVersion": "1.0", "streamerVersion": 1,
        "clientPlatformName": "browser",
        "clientRequestMonitorSettings": [{"monitorId": 0, "positionX": 0, "positionY": 0, "widthInPixels": w,
                                          "heightInPixels": h, "framesPerSecond": fps, "sdrHdrMode": 0,
                                          "displayData": {}, "hdr10PlusGamingData": None, "dpi": 0}],
        "useOps": True, "audioMode": 2, "metaData": meta, "sdrHdrMode": 0, "clientDisplayHdrCapabilities": None,
        "surroundAudioInfo": 0, "remoteControllersBitmap": 0, "clientTimezoneOffset": -offset_s * 1000,
        "enhancedStreamMode": 1, "appLaunchMode": 1, "secureRTSPSupported": False, "partnerCustomData": "",
        "accountLinked": True, "enablePersistingInGameSettings": False, "userAge": 26,
        "requestedStreamingFeatures": {"reflex": False, "bitDepth": 0, "cloudGsync": False, "enabledL4S": False,
                                       "supportedHidDevices": 0, "profile": 0,
                                       "fallbackToLogicalResolution": False, "chromaFormat": 0,
                                       "prefilterMode": 1, "prefilterSharpness": 50, "prefilterNoiseReduction": 0,
                                       "hudStreamingMode": 0}}}


# ---------------------------------------------------------------- respuesta "lista" de CloudMatch

def usage_is(c, n):
    try:
        return int(c.get("usage")) == n
    except (TypeError, ValueError):
        return False


def host_from_url(u):
    for pfx in ("rtsps://", "rtsp://", "wss://", "https://"):
        if u.startswith(pfx):
            h = u[len(pfx):].split("/")[0].split(":")[0]
            return h if h and not h.startswith(".") else None
    return None


def is_zone_host(h):
    return "cloudmatchbeta.nvidiagrid.net" in h or "cloudmatch.nvidiagrid.net" in h


def server_ip(s):
    """El servidor real: ip de la conexión usage 14, si no el host de su resourcePath, si no sessionControlInfo.
    Un host que empieza con "." es el marcador vacío de la cola y no sirve."""
    for c in s.get("connectionInfo") or []:
        if usage_is(c, 14):
            ip = flex(c.get("ip"))
            if ip and not ip.startswith("."):
                return ip
            h = host_from_url(c.get("resourcePath") or "")
            if h:
                return h
    ip = flex((s.get("sessionControlInfo") or {}).get("ip"))
    return ip if ip and not ip.startswith(".") else None


def signaling_url(s, sip):
    conns = s.get("connectionInfo") or []
    c = next((c for c in conns if usage_is(c, 14) and c.get("ip")), None) or \
        next((c for c in conns if c.get("ip")), None) or {}
    raw = c.get("resourcePath") or "/nvst/"
    if raw.startswith(("rtsps://", "rtsp://")):
        print("[aviso] CloudMatch dio un servidor rtsps (el streamer clásico, no WebRTC): puede que nunca llegue "
              "la oferta SDP (ver Kasumi docs/SDP-OFFER-INVESTIGATION.md)")
        h = host_from_url(raw)
        return f"wss://{h}/nvst/" if h else f"wss://{sip}:443/nvst/"
    if raw.startswith(("wss://", "ws://")):
        return raw
    if raw.startswith("/"):
        return f"wss://{sip}:443{raw}"
    return f"wss://{sip}:443/nvst/"


def media_info(s, sip):
    """La dirección de los medios (usage 2, si no 17): se agrega como candidato ICE del servidor."""
    for n in (2, 17):
        for c in s.get("connectionInfo") or []:
            if usage_is(c, n):
                port, ip = c.get("port"), flex(c.get("ip")) or sip
                if port and int(port) > 1024 and int(port) != 443 and ip:
                    return ip, int(port)
    return None


def granted(s):
    """Lo que CloudMatch confirmó: monitorSettings[0] (2026-12: width/height/fps sueltos ya no vienen) y la zona."""
    m = (s.get("monitorSettings") or [None])[0] or {}
    w = m.get("widthInPixels") or s.get("width")
    h = m.get("heightInPixels") or s.get("height")
    fps = m.get("framesPerSecond") or s.get("fps")
    lab = s.get("customHumanReadableLabels") or {}
    zone = ", ".join(str(v) for v in (lab.get("zone"), lab.get("metroRegion")) if v)
    return f"{w}x{h} a {fps} fps" + (f" ({zone})" if zone else "")


def public_ip(host):
    """Una IP a.b.c.d, o un host cuyo primer nombre la trae con guiones (66-22-133-156.cloudmatchbeta...)."""
    if not host:
        return None
    if re.fullmatch(r"\d{1,3}(\.\d{1,3}){3}", host):
        return host
    parts = host.split(".")[0].split("-")
    if len(parts) == 4 and all(p.isdigit() and len(p) <= 3 for p in parts):
        return ".".join(parts)
    return None


def sign_in_url(sig_url, session_id, peer_name):
    u = sig_url.strip()
    if u.startswith("https://"):
        u = "wss://" + u[8:]
    elif u.startswith("http://"):
        u = "ws://" + u[7:]
    elif not u.startswith(("ws://", "wss://")):
        u = "wss://" + u
    u = u.split("?")[0]
    if u.endswith("/sign_in"):
        u = u[:-len("sign_in")]
    return f"{u.rstrip('/')}/sign_in?peer_id={peer_name}&version=3.0&peer_role=1&pairing_id={session_id}"


# ---------------------------------------------------------------- SDP

def sdp_lines(sdp):
    return sdp.replace("\r\n", "\n").split("\n")


def fix_server_ip(sdp, ip):
    """La oferta de NVIDIA trae 0.0.0.0 en c= y en los candidatos: se cambia por la IP real del servidor."""
    if not ip:
        return sdp
    out = []
    for ln in sdp_lines(sdp):
        if ln.startswith("c=IN IP4 0.0.0.0"):
            ln = ln.replace("0.0.0.0", ip, 1)
        elif ln.startswith("a=candidate:"):
            f = ln.split(" ")
            if len(f) >= 6 and f[4] == "0.0.0.0":
                f[4] = ip
                ln = " ".join(f)
        out.append(ln)
    return "\r\n".join(out)


def h264_pts(sdp):
    return {m.group(1) for m in re.finditer(r"^a=rtpmap:(\d+) H264/", sdp, re.M | re.I)}


def h264_for_aiortc(sdp):
    """aiortc solo acepta H.264 si el perfil coincide con los suyos (Baseline): se cambia el profile-level-id de la
    oferta a 42e01f para que lo acepte, y se recuerda el original para ponerlo de vuelta en la respuesta."""
    pts, orig, out = h264_pts(sdp), {}, []
    for ln in sdp_lines(sdp):
        m = re.match(r"a=fmtp:(\d+) ", ln)
        if m and m.group(1) in pts:
            pl = re.search(r"profile-level-id=([0-9a-fA-F]{6})", ln)
            if pl:
                orig[m.group(1)] = pl.group(1)
                ln = ln[:pl.start(1)] + "42e01f" + ln[pl.end(1):]
        out.append(ln)
    return "\r\n".join(out), orig


def restore_h264(sdp, orig):
    out = []
    for ln in sdp_lines(sdp):
        m = re.match(r"a=fmtp:(\d+) ", ln)
        if m and m.group(1) in orig:
            ln = re.sub(r"profile-level-id=[0-9a-fA-F]{6}", "profile-level-id=" + orig[m.group(1)], ln)
        out.append(ln)
    return "\r\n".join(out)


def munge_answer(sdp, kbps):
    """b=AS en video y audio, Opus estéreo (como OpenNOW-Vita)."""
    out, sec = [], ""
    for ln in sdp_lines(sdp):
        if ln.startswith("m="):
            sec = "video" if ln.startswith("m=video") else "audio" if ln.startswith("m=audio") else "otro"
            out.append(ln)
            if sec == "video":
                out.append(f"b=AS:{kbps}")
                if "nack" not in sdp:
                    out += ["a=rtcp-fb:* nack", "a=rtcp-fb:* nack pli"]
            elif sec == "audio":
                out.append("b=AS:256")
            continue
        if ln.startswith("b=AS:"):
            continue
        if sec == "audio" and ln.startswith("a=fmtp:") and "stereo=1" not in ln:
            ln += ";stereo=1;minptime=10"
        out.append(ln)
    return "\r\n".join(out)


def first_attr(sdp, name):
    for ln in sdp_lines(sdp):
        if ln.startswith(f"a={name}:"):
            return ln.split(":", 1)[1].strip()
    return ""


def ri_threshold_ms(offer):
    v = first_attr(offer, "ri.partialReliableThresholdMs")
    try:
        n = int(v, 16) if v.lower().startswith("0x") else int(v)
        return max(1, min(5000, n)) if n > 0 else 300
    except ValueError:
        return 300


def ri_value(offer, name, default):
    v = first_attr(offer, name)
    try:
        return int(v, 16) if v.lower().startswith("0x") else int(v)
    except ValueError:
        return default


def build_nvst_sdp(answer, offer, p):
    """El bloque de parámetros de NVIDIA (nvstSdp) que va junto a la respuesta; valores de OpenNOW-Vita: tamaño
    fijo (sin DRC/DFC: la consola no escala), NACK con cola grande, paquetes repartidos (pacing) para Wi-Fi."""
    kbps, w, h, fps = p["kbps"], p["w"], p["h"], p["fps"]
    lo = min(kbps, max(1000, kbps * 25 // 100))
    start = max(lo, kbps * 75 // 100)
    rows = [
        "v=0", "o=SdpTest test_id_13 14 IN IPv4 127.0.0.1", "s=-", "t=0 0",
        f"a=general.icePassword:{first_attr(answer, 'ice-pwd')}",
        f"a=general.iceUserNameFragment:{first_attr(answer, 'ice-ufrag')}",
        f"a=general.dtlsFingerprint:{first_attr(answer, 'fingerprint')}",
        "m=video 0 RTP/AVP", "a=msid:fbc-video-0",
        "a=vqos.fec.rateDropWindow:10", "a=vqos.fec.minRequiredFecPackets:2",
        "a=vqos.drc.minRequiredBitrateCheckEnabled:1", "a=vqos.fec.repairMinPercent:6",
        "a=vqos.fec.repairPercent:8", "a=vqos.fec.repairMaxPercent:30", "a=vqos.dynamicStreamingMode:0",
        "a=vqos.drc.enable:0", "a=vqos.dfc.enable:0", "a=vqos.dfc.adjustResAndFps:0",
        "a=vqos.resControl.cpmRtc.enable:0", "a=vqos.resControl.cpmRtc.featureMask:0",
        "a=vqos.resControl.cpmRtc.minResolutionPercent:100", "a=vqos.resControl.cpmRtc.resolutionChangeHoldonMs:999999",
        "a=vqos.drc.qpMaxResThresholdAdj:4", "a=vqos.grc.qpMaxResThresholdAdj:4", "a=vqos.drc.iirFilterFactor:100",
        "a=vqos.grc.enable:0", f"a=vqos.grc.maximumBitrateKbps:{kbps}",
        "a=vqos.adjustStreamingFpsDuringOutOfFocus:1", "a=vqos.resControl.cpmRtc.ignoreOutOfFocusWindowState:1",
        "a=vqos.resControl.perfHistory.rtcIgnoreOutOfFocusWindowState:1", "a=video.dx9EnableNv12:1",
        "a=video.dx9EnableHdr:1", "a=vqos.qpg.enable:1", "a=vqos.resControl.qp.qpg.featureSetting:7",
        "a=bwe.useOwdCongestionControl:1", "a=video.enableRtpNack:1", "a=vqos.bw.txRxLag.minFeedbackTxDeltaMs:200",
        "a=vqos.drc.bitrateIirFilterFactor:18", "a=video.packetSize:1140", "a=video.rtpNackQueueLength:1024",
        "a=video.rtpNackQueueMaxPackets:512", "a=video.rtpNackMaxPacketCount:25", "a=packetPacing.numGroups:6",
        "a=packetPacing.minNumPacketsPerGroup:10", "a=packetPacing.minNumPacketsFrame:10",
        "a=packetPacing.maxDelayUs:1250", "a=video.mapRtpTimestampsToFrames:1", "a=video.encoderCscMode:3",
        "a=video.dynamicRangeMode:0", "a=video.bitDepth:8", "a=video.scalingFeature1:0",
        "a=video.prefilterParams.prefilterModel:0", "a=vqos.bllFec.enable:0",
        f"a=video.clientViewportWd:{w}", f"a=video.clientViewportHt:{h}", f"a=video.maxFPS:{fps}",
        "a=video.maxNumReferenceFrames:4", f"a=video.initialBitrateKbps:{start}",
        f"a=video.initialPeakBitrateKbps:{kbps}", f"a=vqos.bw.maximumBitrateKbps:{kbps}",
        f"a=vqos.bw.minimumBitrateKbps:{lo}", f"a=vqos.bw.peakBitrateKbps:{kbps}",
        f"a=vqos.bw.serverPeakBitrateKbps:{kbps}", "a=vqos.bw.enableBandwidthEstimation:1",
        "a=vqos.bw.disableBitrateLimit:0",
        "m=audio 0 RTP/AVP", "a=msid:audio",
        "m=application 0 RTP/AVP", "a=msid:input_1",
        f"a=ri.partialReliableThresholdMs:{ri_threshold_ms(offer)}",
        f"a=ri.hidDeviceMask:{ri_value(offer, 'ri.hidDeviceMask', 0xFFFFFFFF)}",
        f"a=ri.enablePartiallyReliableTransferGamepad:{ri_value(offer, 'ri.enablePartiallyReliableTransferGamepad', 0x0F)}",
        f"a=ri.enablePartiallyReliableTransferHid:{ri_value(offer, 'ri.enablePartiallyReliableTransferHid', 0xFFFFFFFF)}",
    ]
    return "\r\n".join(rows) + "\r\n"


# ---------------------------------------------------------------- WebSocket mínimo (RFC 6455)
# Python no trae WebSocket y no quiero instalar nada más; además es lo mismo que la Wii U tendrá que hacer en C
# (nuestro curl se compiló sin websockets).

def ws_mask(data, mask):
    if not data:
        return b""
    m = (mask * (len(data) // 4 + 1))[:len(data)]
    return (int.from_bytes(data, "big") ^ int.from_bytes(m, "big")).to_bytes(len(data), "big")


class WebSocket:
    GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

    def __init__(self, reader, writer, headers):
        self.reader, self.writer, self.headers = reader, writer, headers
        self.lock = asyncio.Lock()
        self.closed = False

    @classmethod
    async def connect(cls, url, headers, timeout=15, ssl_context=None):
        u = urllib.parse.urlsplit(url)
        secure = u.scheme == "wss"
        port = u.port or (443 if secure else 80)
        ctx = (ssl_context or ssl.create_default_context()) if secure else None
        reader, writer = await asyncio.wait_for(
            asyncio.open_connection(u.hostname, port, ssl=ctx, server_hostname=u.hostname if secure else None),
            timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        path = (u.path or "/") + ("?" + u.query if u.query else "")
        host = u.hostname if port == (443 if secure else 80) else f"{u.hostname}:{port}"
        req = [f"GET {path} HTTP/1.1", f"Host: {host}", "Upgrade: websocket", "Connection: Upgrade",
               f"Sec-WebSocket-Key: {key}", "Sec-WebSocket-Version: 13"]
        req += [f"{k}: {v}" for k, v in headers.items()]
        writer.write(("\r\n".join(req) + "\r\n\r\n").encode())
        await writer.drain()
        head = await asyncio.wait_for(reader.readuntil(b"\r\n\r\n"), timeout)
        lines = head.decode("latin-1").split("\r\n")
        if len(lines[0].split(" ")) < 2 or lines[0].split(" ")[1] != "101":
            writer.close()
            raise ConnectionError(f"el servidor no aceptó el WebSocket: {lines[0]}")
        hdrs = {}
        for ln in lines[1:]:
            if ":" in ln:
                k, v = ln.split(":", 1)
                hdrs[k.strip().lower()] = v.strip()
        expect = base64.b64encode(hashlib.sha1((key + cls.GUID).encode()).digest()).decode()
        if hdrs.get("sec-websocket-accept") != expect:
            writer.close()
            raise ConnectionError("Sec-WebSocket-Accept no coincide")
        return cls(reader, writer, hdrs)

    async def _send(self, opcode, payload):
        n = len(payload)
        hdr = bytearray([0x80 | opcode])
        if n < 126:
            hdr.append(0x80 | n)
        elif n < 65536:
            hdr.append(0x80 | 126)
            hdr += struct.pack(">H", n)
        else:
            hdr.append(0x80 | 127)
            hdr += struct.pack(">Q", n)
        mask = os.urandom(4)
        async with self.lock:
            if self.closed:
                return
            self.writer.write(bytes(hdr) + mask + ws_mask(payload, mask))
            await self.writer.drain()

    async def send_text(self, text):
        await self._send(1, text.encode())

    async def recv(self):
        """-> el siguiente mensaje (str si es texto, bytes si es binario), None si se cerró."""
        parts, kind = [], None
        try:
            while True:
                b0, b1 = await self.reader.readexactly(2)
                op, n = b0 & 0x0F, b1 & 0x7F
                if n == 126:
                    n = struct.unpack(">H", await self.reader.readexactly(2))[0]
                elif n == 127:
                    n = struct.unpack(">Q", await self.reader.readexactly(8))[0]
                mask = await self.reader.readexactly(4) if b1 & 0x80 else None
                data = await self.reader.readexactly(n) if n else b""
                if mask:
                    data = ws_mask(data, mask)
                if op == 8:
                    self.close_code = struct.unpack(">H", data[:2])[0] if len(data) >= 2 else None
                    try:
                        await self._send(8, data[:2])
                    except OSError:
                        pass
                    self.closed = True
                    return None
                if op == 9:
                    await self._send(10, data)
                    continue
                if op == 10:
                    continue
                if op in (1, 2):
                    kind, parts = op, [data]
                elif op == 0 and kind:
                    parts.append(data)
                else:
                    continue
                if b0 & 0x80:
                    msg = b"".join(parts)
                    return msg.decode("utf-8", "replace") if kind == 1 else msg
        except (asyncio.IncompleteReadError, ConnectionError, OSError):
            self.closed = True
            return None

    async def close(self):
        if not self.closed:
            try:
                await self._send(8, struct.pack(">H", 1000))
            except OSError:
                pass
            self.closed = True
        try:
            self.writer.close()
        except Exception:
            pass


# ---------------------------------------------------------------- señalización NVST

class Signaling:
    """JSON por el WebSocket: cada mensaje con "ackid" se confirma con {"ack": id}, latidos {"hb": 1}, la oferta
    SDP y los candidatos ICE llegan dentro de peer_msg.msg (otro JSON en texto)."""

    def __init__(self, ws, peer_name, p, verbose):
        self.ws, self.name, self.p, self.verbose = ws, peer_name, p, verbose
        self.local_id, self.remote_id, self.ack = 0, 1, 0
        self.offer = asyncio.get_running_loop().create_future()
        self.remote_ice = asyncio.Queue()
        self.end_reason = None
        self.server_name = None

    async def send(self, obj):
        await self.ws.send_text(json.dumps(obj, separators=(",", ":")))

    async def send_peer(self, msg):
        self.ack += 1
        await self.send({"peer_msg": {"from": self.local_id, "to": self.remote_id, "msg": msg}, "ackid": self.ack})

    async def send_peer_info_v2(self):
        """Lo que manda OpenNOW-Vita al conectar; aquí solo si la oferta no llega sola (el navegador no lo manda)."""
        self.ack += 1
        await self.send({"ackid": self.ack, "peer_info": {
            "browser": "Chrome", "browserVersion": "152", "connected": True, "id": self.local_id,
            "name": self.name, "peerRole": 1, "resolution": f"{self.p['w']}x{self.p['h']}", "version": 2}})

    async def heartbeat(self):
        while not self.ws.closed:
            await asyncio.sleep(5)
            await self.send({"hb": 1})

    async def run(self):
        try:
            while True:
                text = await self.ws.recv()
                if text is None:
                    self.end_reason = f"el servidor cerró la señalización (código {getattr(self.ws, 'close_code', None)})"
                    break
                if isinstance(text, bytes):
                    continue
                if not await self.handle(text):
                    break
        except Exception as e:
            self.end_reason = f"error en la señalización: {e!r}"
        if not self.offer.done():
            self.offer.set_exception(ConnectionError(self.end_reason or "señalización terminada"))

    async def handle(self, text):
        try:
            m = json.loads(text)
        except ValueError:
            return True
        if not isinstance(m, dict):
            return True
        pi = m.get("peer_info")
        own = isinstance(pi, dict) and pi.get("name") == self.name
        if isinstance(pi, dict) and pi.get("id") is not None:
            if own:
                self.local_id = int(pi["id"])
                print(f"[señal] el servidor nos dio el id {self.local_id}")
            else:
                self.remote_id = int(pi["id"])
                self.server_name = pi.get("name")
                print(f"[señal] streamer: id {self.remote_id} '{pi.get('name')}' "
                      f"(signalingVersion {pi.get('signalingVersion')})")
        if "ackid" in m and not own:
            await self.send({"ack": m["ackid"]})
        if "hb" in m:
            await self.send({"hb": 1})
            return True
        if m.get("error"):
            print(f"[señal] error del servidor: {m.get('error')}")
            if m.get("error") == "peerRemoved":
                self.end_reason = "peerRemoved"
                return False
        pm = m.get("peer_msg")
        if not isinstance(pm, dict):
            if self.verbose and not ("ack" in m and len(m) == 1):
                print(f"[señal] {text[:300]}")
            return True
        if pm.get("from") is not None:
            self.remote_id = int(pm["from"])
        msg = pm.get("msg")
        if not isinstance(msg, str):
            return True
        if msg.strip() == "BYE":
            self.end_reason = "el streamer dijo BYE"
            return False
        try:
            payload = json.loads(msg)
        except ValueError:
            if self.verbose:
                print(f"[señal] peer_msg no JSON: {msg[:200]}")
            return True
        if payload.get("type") == "offer" and not self.offer.done():
            self.offer.set_result(payload)
        elif isinstance(payload.get("candidate"), str):
            await self.remote_ice.put(payload)
        elif self.verbose:
            print(f"[señal] peer_msg: {msg[:300]}")
        return True


# ---------------------------------------------------------------- captura del H.264

class H264Dump:
    """Escribe las unidades de acceso H.264 que aiortc arma del RTP (Annex B) a un archivo, desde el primer cuadro
    clave (IDR) con SPS/PPS delante, para que el archivo se reproduzca solo (ffplay, el reproductor de la Wii U)."""

    START = b"\x00\x00\x00\x01"

    def __init__(self, path):
        self.path, self.f = path, None     # el archivo se crea con el primer cuadro clave: si no llega, no queda nada
        self.closed = False
        self.lock = threading.Lock()   # aiortc decodifica en un hilo propio
        self.sps = self.pps = None
        self.started = False
        self.frames = self.idr = self.bytes = self.biggest = 0
        self.t_first = self.t_last = None

    def add(self, au):
        nals = [n for n in re.split(b"\x00\x00\x00\x01|\x00\x00\x01", au) if n]
        types = [n[0] & 0x1F for n in nals]
        for n, t in zip(nals, types):
            if t == 7:
                self.sps = n
            elif t == 8:
                self.pps = n
        with self.lock:
            if self.closed:
                return
            if not self.started:
                if 5 not in types or not (self.sps and self.pps):
                    return
                self.started = True
                self.f = open(self.path, "wb")
                if 7 not in types:
                    au = self.START + self.sps + self.START + self.pps + au
                print(f"[h264] primer cuadro clave: guardando en {self.path}", flush=True)
            self.f.write(au)
            self.frames += 1
            self.idr += 5 in types
            self.bytes += len(au)
            self.biggest = max(self.biggest, len(au))
            now = time.time()
            self.t_first = self.t_first or now
            self.t_last = now

    def close(self):
        with self.lock:
            f, self.f, self.closed = self.f, None, True
        if f:
            f.close()
            dur = (self.t_last or 0) - (self.t_first or 0)
            kbps = self.bytes * 8 / dur / 1000 if dur > 0 else 0
            print(f"[h264] {self.frames} cuadros ({self.idr} clave), {self.bytes / 1e6:.1f} MB, promedio "
                  f"{kbps:.0f} kbps, el mayor {self.biggest / 1024:.0f} KB -> {self.path}")


def hook_h264_dump(dump):
    from aiortc.codecs import h264 as aiortc_h264
    original = aiortc_h264.H264Decoder.decode

    def decode(self, encoded_frame):
        try:
            dump.add(encoded_frame.data)
        except Exception as e:
            print(f"[h264] error al guardar: {e}", flush=True)
        return original(self, encoded_frame)

    aiortc_h264.H264Decoder.decode = decode


# Lo que aiortc le dice al servidor de video. aiortc no hace transport-cc (lo único con que NVIDIA ofrece medir el
# ancho de banda) ni REMB sin abs-send-time, y pide un cuadro clave (PLI) cada vez que pierde algo: en la primera
# prueba real (2026-12-08) NVIDIA se quedó en ~1 Mbps y mandó 107 cuadros clave en 60 s.
RTCP_SENT = {"pli": 0, "remb": 0}


def hook_rtcp_counters():
    from aiortc.rtcrtpreceiver import RTCRtpReceiver
    original = RTCRtpReceiver._send_rtcp_pli

    async def pli(self, media_ssrc):
        RTCP_SENT["pli"] += 1
        return await original(self, media_ssrc)

    RTCRtpReceiver._send_rtcp_pli = pli


async def send_remb(receiver, media_ssrc, kbps):
    """REMB (RTCP PSFB 15) con el tope pedido, como OpenNOW-Vita cuando cambia el bitrate."""
    from aiortc.rtp import RTCP_PSFB_APP, RtcpPsfbPacket, pack_remb_fci
    own = getattr(receiver, "_RTCRtpReceiver__rtcp_ssrc", None)
    if own is None or not media_ssrc:
        return
    await receiver._send_rtcp([RtcpPsfbPacket(fmt=RTCP_PSFB_APP, ssrc=own, media_ssrc=0,
                                              fci=pack_remb_fci(int(kbps) * 1000, [media_ssrc]))])
    RTCP_SENT["remb"] += 1


def video_in(rep):
    """Las estadísticas de video entrante de aiortc (inbound-rtp)."""
    return [x for x in rep.values() if x.type == "inbound-rtp" and getattr(x, "kind", "") == "video"]


# ---------------------------------------------------------------- la prueba

async def cmd_test_async(a):
    from aiortc import RTCPeerConnection, RTCSessionDescription, RTCConfiguration, RTCIceServer
    from aiortc.rtcrtpreceiver import RTCRtpReceiver
    from aiortc.sdp import candidate_from_sdp

    p = dict(PRESETS[a.preset])
    for k in ("w", "h", "fps", "kbps"):
        if getattr(a, k) is not None:
            p[k] = getattr(a, k)
    print(f"[test] preset {a.preset}: {p}")
    os.makedirs(a.carpeta, exist_ok=True)
    tag = getattr(a, "tag", None) or f"{a.preset}_{time.strftime('%Y%m%d_%H%M%S')}"
    h264_path = a.h264 or os.path.join(a.carpeta, f"gfn_{tag}.h264")

    def save(name, text):
        path = os.path.join(a.carpeta, f"{tag}_{name}")
        with open(path, "w", encoding="utf-8", newline="") as f:
            f.write(text if isinstance(text, str) else json.dumps(text, indent=1))
        return path

    t = await asyncio.to_thread(fresh_tokens)
    cid = str(uuid.uuid4())
    H = cloudmatch_headers(t, cid)

    def call(method, url, body=None):
        return http(method, url, body, H)

    # una sesión que quedó abierta (otra prueba, el navegador) ocupa el lugar
    for s in await asyncio.to_thread(list_sessions, t, cid) or []:
        sid = flex(s.get("sessionId"))
        if sid and status_code(s.get("status")) != 4:
            st = await asyncio.to_thread(delete_session, t, cid, CLOUDMATCH, sid)
            print(f"[test] cerrada una sesión que seguía abierta ({s.get('status')}): HTTP {st}")

    url = f"{CLOUDMATCH}/v2/session?keyboardLayout=us&languageCode={GAME_LANG}"
    body = session_body(a.app, t["device_id"], p)
    st = js = None
    for i in range(6):
        st, js = await asyncio.to_thread(call, "POST", url, body)
        if st in (0, 408, 425, 429) or st >= 500:
            print(f"[test] CloudMatch respondió HTTP {st}; reintento en {2 << i} s")
            await asyncio.sleep(2 << i)
            continue
        break
    if st != 200 or not request_ok(js):
        sys.exit(f"[ERROR] no se pudo crear la sesión: HTTP {st}: {describe(js)}\n{str(js)[:800]}")
    sess = js["session"]
    sid, base = flex(sess.get("sessionId")), CLOUDMATCH
    print(f"[test] sesión creada")

    pc = ws = None
    tasks = []
    stats = {"frames": 0, "sizes": {}, "first": None, "last": None}
    try:
        # ---- la cola
        t0, answered, last, errors = time.time(), set(), None, 0
        while True:
            st, js = await asyncio.to_thread(call, "GET", f"{base}/v2/session/{sid}")
            if st in (0, 408) or st >= 500:
                if "APP_PATCHING" in str(js):
                    print("[cola] el juego se está actualizando en el servidor; espero")
                    errors = 0
                else:
                    errors += 1
                    if errors > 12:
                        sys.exit(f"[ERROR] CloudMatch sigue fallando: HTTP {st}: {describe(js)}")
                await asyncio.sleep(min(15, 2 << min(errors, 3)))
                continue
            errors = 0
            if st != 200 or not request_ok(js):
                sys.exit(f"[ERROR] la sesión falló: HTTP {st}: {describe(js)}\n{str(js)[:800]}")
            s = js["session"]
            for ad in s.get("sessionAds") or s.get("ads") or []:
                ad_id = flex(ad.get("adId")) if isinstance(ad, dict) else None
                if ad_id and ad_id not in answered:
                    # lo que manda el cliente web cuando no puede mostrar el anuncio (Kasumi / OpenNOW-Vita)
                    ab = {"action": 6, "adUpdates": [{"adId": ad_id, "adAction": 5,
                                                      "clientTimestamp": int(time.time()),
                                                      "cancelReason": "FAILED_TO_REQUEST_ADS",
                                                      "watchedTimeInMs": 0, "pausedTimeInMs": 0,
                                                      "adDurationInMs": 0}]}
                    st2, r2 = await asyncio.to_thread(call, "PUT", f"{base}/v2/session/{sid}", ab)
                    print(f"[cola] anuncio {ad_id[:24]}: respondido 'no se pudo mostrar' -> HTTP {st2}")
                    if 200 <= st2 < 300:
                        answered.add(ad_id)
            info = s.get("seatSetupInfo") or {}
            line = (f"estado {s.get('status')}, lugar en la fila {info.get('queuePosition')}, "
                    f"espera estimada {info.get('seatSetupEta')}, paso {info.get('seatSetupStep')}"
                    + (", con anuncios" if s.get("sessionAdsRequired") else ""))
            if line != last:
                print(f"[cola] {line} ({time.time() - t0:.0f} s)", flush=True)
                last = line
            if status_code(s.get("status")) in (2, 3):
                break
            if time.time() - t0 > a.espera * 60:
                sys.exit(f"[ERROR] {a.espera} min en la fila; me rindo")
            await asyncio.sleep(2)

        # ---- el servidor asignado
        real = server_ip(s)
        if real and is_zone_host(base) and not is_zone_host(real):
            st2, js2 = await asyncio.to_thread(call, "GET", f"https://{real}/v2/session/{sid}")
            if st2 == 200 and request_ok(js2):
                js, s, base = js2, js2["session"], f"https://{real}"
                real = server_ip(s) or real
        save("sesion.json", js)
        sig_url = signaling_url(s, real)
        media = media_info(s, real)
        ice = [] if os.environ.get("GFN_SIN_STUN") else [RTCIceServer("stun:stun.l.google.com:19302")]
        n_google = len(ice)
        for srv in ((s.get("iceServerConfiguration") or {}).get("iceServers") or []):
            urls = srv.get("urls")
            urls = [urls] if isinstance(urls, str) else list(urls or [])
            if urls:
                ice.append(RTCIceServer(urls, srv.get("username"), srv.get("credential")))
        where = f"{media[0]}:{media[1]}" if media else "por la señalización"
        print(f"[test] servidor listo en {time.time() - t0:.0f} s: CloudMatch dice {granted(s)}; gpu "
              f"{s.get('gpuType')}; medios {where}; {len(ice) - n_google} servidores ICE de NVIDIA")

        # ---- señalización
        peer_name = f"peer-{random.randrange(10 ** 10)}"
        ws = await WebSocket.connect(sign_in_url(sig_url, sid, peer_name),
                                     {"Sec-WebSocket-Protocol": f"x-nv-sessionid.{sid}", "Origin": PLAY,
                                      "User-Agent": UA})
        print(f"[señal] WebSocket abierto ({urllib.parse.urlsplit(sig_url).hostname})")
        sig = Signaling(ws, peer_name, p, a.verbose)
        tasks += [asyncio.ensure_future(sig.run()), asyncio.ensure_future(sig.heartbeat())]
        try:
            try:
                offer = await asyncio.wait_for(asyncio.shield(sig.offer), 10)
            except asyncio.TimeoutError:
                print("[señal] 10 s sin oferta: mando peer_info v2 (como OpenNOW-Vita)")
                await sig.send_peer_info_v2()
                offer = await asyncio.wait_for(sig.offer, 20)
        except asyncio.TimeoutError:
            sys.exit("[ERROR] 30 s sin oferta SDP del servidor")
        except ConnectionError as e:
            sys.exit(f"[ERROR] sin oferta SDP: {e}")
        offer_sdp = offer.get("sdp") or ""
        save("oferta.sdp", offer_sdp)
        if offer.get("nvstSdp"):
            save("oferta_nvst.sdp", offer["nvstSdp"])
        for ln in sdp_lines(offer_sdp):
            if ln.startswith(("m=", "a=rtpmap:", "a=group:", "a=ice-lite")) or \
                    (ln.startswith("a=fmtp:") and ln.split(" ")[0][7:] in h264_pts(offer_sdp)):
                print(f"[oferta] {ln}")

        # ---- WebRTC
        ip = public_ip(real) or public_ip(media[0] if media else "")
        fixed, h264_orig = h264_for_aiortc(fix_server_ip(offer_sdp, ip))
        pc = RTCPeerConnection(RTCConfiguration(ice))

        async def eat(track):
            while True:
                try:
                    f = await track.recv()
                except Exception:
                    return
                if track.kind != "video":
                    continue
                now = time.time()
                key = f"{f.width}x{f.height}"
                if key not in stats["sizes"]:
                    print(f"[video] NUEVO TAMAÑO {key} a los {now - (stats['first'] or now):.1f} s", flush=True)
                stats["sizes"][key] = stats["sizes"].get(key, 0) + 1
                stats["frames"] += 1
                stats["first"] = stats["first"] or now
                stats["last"] = now

        pc.on("track", lambda tr: asyncio.ensure_future(eat(tr)))
        pc.on("connectionstatechange", lambda: print(f"[webrtc] {pc.connectionState}", flush=True))

        def watch(ch):
            seen = [0]
            ch.on("open", lambda: print(f"[datos] canal '{ch.label}' abierto"))

            def on_msg(m):
                seen[0] += 1
                if seen[0] <= 5 or a.verbose:
                    shown = m[:200] if isinstance(m, str) else m[:24].hex(" ")
                    print(f"[datos] '{ch.label}' ({len(m)} bytes): {shown}")
            ch.on("message", on_msg)

        pc.on("datachannel", lambda ch: (print(f"[datos] el servidor abrió '{ch.label}'"), watch(ch)))
        # solo H.264 (lo único que decodifica la Wii U); aiortc fija los códecs al leer la oferta, así que el
        # transceptor va antes, y aiortc lo usa para la sección m=video de la oferta
        vt = pc.addTransceiver("video", direction="recvonly")
        vt.setCodecPreferences([c for c in RTCRtpReceiver.getCapabilities("video").codecs
                                if c.mimeType.lower() in ("video/h264", "video/rtx")])
        await pc.setRemoteDescription(RTCSessionDescription(fixed, "offer"))
        mid0 = first_attr(fixed, "mid") or "0"
        if media:
            mip = public_ip(media[0]) or ip
            if mip:
                c = candidate_from_sdp(f"1 1 UDP 2122260223 {mip} {media[1]} typ host")
                c.sdpMid, c.sdpMLineIndex = mid0, 0
                await pc.addIceCandidate(c)
                print(f"[ice] candidato del servidor (medios) {mip}:{media[1]}")
        for label, opts in (("input_channel_v1", {}),
                            ("input_channel_partially_reliable",
                             {"ordered": False, "maxPacketLifeTime": ri_threshold_ms(offer_sdp)})):
            watch(pc.createDataChannel(label, **opts))
        await pc.setLocalDescription(await pc.createAnswer())   # aiortc junta aquí todos sus candidatos
        local = pc.localDescription.sdp
        answer = munge_answer(restore_h264(local, h264_orig), p["kbps"])
        nvst = build_nvst_sdp(local, offer_sdp, p)
        save("respuesta.sdp", answer)
        save("respuesta_nvst.sdp", nvst)
        for ln in sdp_lines(answer):
            if ln.startswith(("m=", "a=rtpmap:", "a=setup:")) or \
                    (ln.startswith("a=fmtp:") and ln.split(" ")[0][7:] in h264_orig):
                print(f"[respuesta] {ln}")
        await sig.send_peer(json.dumps({"type": "answer", "sdp": answer, "nvstSdp": nvst}))
        ufrag = first_attr(local, "ice-ufrag")
        cands = [ln[2:] for ln in sdp_lines(local) if ln.startswith("a=candidate:") and " udp " in ln.lower()]
        for c in dict.fromkeys(cands):
            await sig.send_peer(json.dumps({"candidate": c, "sdpMid": mid0, "sdpMLineIndex": 0,
                                            "usernameFragment": ufrag}))
        print(f"[ice] mandados {len(set(cands))} candidatos propios")

        async def remote_ice():
            while True:
                r = await sig.remote_ice.get()
                cand = r["candidate"]
                if not cand or " tcp " in cand.lower():
                    continue
                cand = fix_server_ip("a=" + cand, ip)[2:]
                try:
                    c = candidate_from_sdp(cand.split(":", 1)[1])
                    c.sdpMid, c.sdpMLineIndex = r.get("sdpMid") or mid0, r.get("sdpMLineIndex") or 0
                    await pc.addIceCandidate(c)
                    print(f"[ice] candidato remoto: {cand}")
                except Exception as e:
                    print(f"[ice] candidato remoto no válido ({e}): {cand}")
        tasks.append(asyncio.ensure_future(remote_ice()))

        # ---- medir
        t_conn = time.time()
        last_print, last_bytes, last_frames, last_t = time.time(), 0, 0, time.time()
        while True:
            await asyncio.sleep(1)
            if a.remb and stats["first"]:
                vin = video_in(await pc.getStats())
                if vin:
                    await send_remb(vt.receiver, vin[0].ssrc, p["kbps"])
            if sig.end_reason and not stats["first"]:
                sys.exit(f"[ERROR] {sig.end_reason}")
            if stats["first"] and time.time() - stats["first"] > a.segundos:
                break
            if not stats["first"] and time.time() - t_conn > 45:
                sys.exit("[ERROR] 45 s sin video después de mandar la respuesta")
            if time.time() - last_print >= 5:
                vin = video_in(await pc.getStats())
                b = sum(getattr(x, "bytesReceived", 0) for x in vin)
                stats["lost"] = sum(getattr(x, "packetsLost", 0) or 0 for x in vin)
                stats["nack"] = sum(getattr(x, "nackCount", 0) or 0 for x in vin)
                now = time.time()
                print(f"[video] {stats['frames']} cuadros, {(stats['frames'] - last_frames) / (now - last_t):.1f} fps,"
                      f" {(b - last_bytes) * 8 / (now - last_t) / 1000:.0f} kbps, tamaños {stats['sizes']}; perdidos "
                      f"{stats['lost']}, NACK {stats['nack']}, PLI {RTCP_SENT['pli']}"
                      + (f", REMB {RTCP_SENT['remb']}" if a.remb else ""), flush=True)
                last_print, last_bytes, last_frames, last_t = now, b, stats["frames"], now
    finally:
        for task in tasks:
            task.cancel()
        if pc:
            await pc.close()
        if ws:
            await ws.close()
        dump_close = getattr(a, "_dump", None)
        if dump_close:
            dump_close.close()
        for b in dict.fromkeys([base, CLOUDMATCH]):
            st = await asyncio.to_thread(delete_session, t, cid, b, sid)
            if 200 <= st < 300 or st == 404:
                break
        print(f"[test] sesión cerrada (HTTP {st})")

    dur = (stats["last"] or 0) - (stats["first"] or 0)
    print("\n==== RESULTADO ====")
    print(f"pedido: {p['w']}x{p['h']} a {p['fps']} fps, tope {p['kbps']} kbps (preset {a.preset})")
    print(f"CloudMatch: {granted(s)}")
    print(f"recibido: {stats['sizes'] or 'NADA'}; {stats['frames']} cuadros en {dur:.1f} s "
          f"({stats['frames'] / dur if dur > 0 else 0:.1f} fps)")
    print(f"red: {stats.get('lost', '?')} paquetes perdidos, {stats.get('nack', '?')} NACK, {RTCP_SENT['pli']} PLI "
          f"(pedidos de cuadro clave)" + (f", {RTCP_SENT['remb']} REMB a {p['kbps']} kbps" if a.remb else
                                         ", sin REMB"))
    if os.path.exists(h264_path) and os.path.getsize(h264_path):
        print()
        analyze(h264_path, p["fps"])
        print(f"\nPara la Wii U: copia {h264_path} a SD:/wiiu/greenu/ y ábrelo con greenu_reproductor.wuhb "
              f"(el reproductor de la fase 1 de GreenU)")


def cmd_test(a):
    os.makedirs(a.carpeta, exist_ok=True)
    a.tag = f"{a.preset}_{time.strftime('%Y%m%d_%H%M%S')}"   # el mismo nombre para el video y los SDP/sesión
    if not a.h264:
        a.h264 = os.path.join(a.carpeta, f"gfn_{a.tag}.h264")
    dump = H264Dump(a.h264)
    hook_h264_dump(dump)
    hook_rtcp_counters()
    a._dump = dump
    try:
        asyncio.run(cmd_test_async(a))
    except KeyboardInterrupt:
        print("\n[test] interrumpido")


# ---------------------------------------------------------------- análisis del H.264

def unescape(nal):
    return re.sub(b"\x00\x00\x03(?=[\x00-\x03])", b"\x00\x00", nal)


class Bits:
    def __init__(self, data):
        self.d, self.p = data, 0

    def u(self, n):
        v = 0
        for _ in range(n):
            byte = self.d[self.p >> 3] if (self.p >> 3) < len(self.d) else 0
            v = (v << 1) | ((byte >> (7 - (self.p & 7))) & 1)
            self.p += 1
        return v

    def ue(self):
        z = 0
        while self.u(1) == 0:
            z += 1
            if z > 31:
                raise ValueError("Exp-Golomb inválido")
        return (1 << z) - 1 + self.u(z)

    def se(self):
        k = self.ue()
        return (k + 1) // 2 if k & 1 else -(k // 2)


HIGH_PROFILES = (100, 110, 122, 244, 44, 83, 86, 118, 128, 138, 139, 134, 135)
PROFILE_NAMES = {66: "Baseline", 77: "Main", 88: "Extended", 100: "High", 110: "High 10", 122: "High 4:2:2",
                 244: "High 4:4:4"}


def parse_sps(nal):
    r = Bits(unescape(nal[1:]))
    sps = {"profile": r.u(8), "constraints": r.u(8), "level": r.u(8)}
    r.ue()
    sps["chroma"] = 1
    if sps["profile"] in HIGH_PROFILES:
        sps["chroma"] = r.ue()
        if sps["chroma"] == 3:
            r.u(1)
        sps["bit_depth"] = r.ue() + 8
        r.ue()
        r.u(1)
        if r.u(1):
            for i in range(12 if sps["chroma"] == 3 else 8):
                if r.u(1):
                    last = nxt = 8
                    for _ in range(16 if i < 6 else 64):
                        if nxt:
                            nxt = (last + r.se() + 256) % 256
                        last = nxt or last
    r.ue()   # log2_max_frame_num
    sps["poc_type"] = r.ue()
    if sps["poc_type"] == 0:
        r.ue()
    elif sps["poc_type"] == 1:
        r.u(1)
        r.se()
        r.se()
        for _ in range(r.ue()):
            r.se()
    sps["ref_frames"] = r.ue()
    r.u(1)
    wmb, hmap = r.ue() + 1, r.ue() + 1
    sps["frame_mbs_only"] = r.u(1)
    if not sps["frame_mbs_only"]:
        r.u(1)
    r.u(1)
    crop = [r.ue() for _ in range(4)] if r.u(1) else [0, 0, 0, 0]
    k = 2 - sps["frame_mbs_only"]
    sps["width"] = wmb * 16 - 2 * (crop[0] + crop[1])
    sps["height"] = k * hmap * 16 - 2 * k * (crop[2] + crop[3])
    return sps


def parse_pps(nal):
    r = Bits(unescape(nal[1:]))
    r.ue()
    r.ue()
    return {"cabac": r.u(1)}


def analyze(path, fps=60):
    with open(path, "rb") as f:
        data = f.read()
    starts = [m.end() for m in re.finditer(b"\x00\x00\x01", data)]
    nals = [data[s:(starts[i + 1] - 3 if i + 1 < len(starts) else len(data))].rstrip(b"\x00")
            for i, s in enumerate(starts)]
    sps_set, pps_set = {}, {}
    frames, au_sizes, idr_frames, slice_types, slices = 0, [], [], {}, 0
    cur, in_vcl, other = 0, False, {}
    for n in nals:
        if not n:
            continue
        t = n[0] & 0x1F
        size = len(n) + 4
        first_mb = None
        if t in (1, 5):
            r = Bits(unescape(n[1:12]))
            first_mb = r.ue()
            st = r.ue() % 5
            slice_types["PBIpi"[st]] = slice_types.get("PBIpi"[st], 0) + 1
            slices += 1
        new_au = (t in (6, 7, 8, 9) or 14 <= t <= 18) and in_vcl or (first_mb == 0 and in_vcl)
        if new_au:
            au_sizes.append(cur)
            cur, in_vcl = 0, False
        cur += size
        if t in (1, 5):
            if first_mb == 0:
                frames += 1
                if t == 5:
                    idr_frames.append(frames)
            in_vcl = True
        elif t == 7:
            s = parse_sps(n)
            sps_set[(s["profile"], s["level"], s["width"], s["height"], s["ref_frames"], s["poc_type"])] = s
        elif t == 8:
            pps_set[parse_pps(n)["cabac"]] = True
        else:
            other[t] = other.get(t, 0) + 1
    if cur:
        au_sizes.append(cur)
    print(f"==== {os.path.basename(path)}: {len(data) / 1e6:.1f} MB, {frames} cuadros ====")
    for s in sps_set.values():
        print(f"SPS: {PROFILE_NAMES.get(s['profile'], s['profile'])} (profile_idc {s['profile']}, "
              f"constraints 0x{s['constraints']:02x}) nivel {s['level'] / 10:g}, {s['width']}x{s['height']}, "
              f"{s['ref_frames']} cuadros de referencia, poc_type {s['poc_type']}, "
              f"{'progresivo' if s['frame_mbs_only'] else 'ENTRELAZADO'}, chroma {s['chroma']}"
              + (f", {s['bit_depth']} bits" if 'bit_depth' in s else ""))
    print(f"PPS: entropía {', '.join('CABAC' if c else 'CAVLC' for c in pps_set)}")
    print(f"cortes (slices) por cuadro: {slices / frames if frames else 0:.2f}; tipos {slice_types}")
    if other:
        names = {6: "SEI", 9: "AUD", 12: "relleno"}
        print("otras NAL: " + ", ".join(f"{names.get(k, k)} x{v}" for k, v in sorted(other.items())))
    if au_sizes:
        avg = sum(au_sizes) / len(au_sizes)
        print(f"cuadro: promedio {avg / 1024:.1f} KB, el mayor {max(au_sizes) / 1024:.0f} KB; "
              f"a {fps} fps = {avg * 8 * fps / 1000:.0f} kbps")
    gaps = [b - a for a, b in zip(idr_frames, idr_frames[1:])]
    print(f"cuadros clave (IDR): {len(idr_frames)}" + (
        f", cada {min(gaps) / fps:.1f}-{max(gaps) / fps:.1f} s" if gaps else ""))
    # lo que sabemos de h264.rpl (GreenU fase 1): Baseline/Main/High hasta nivel 4.2 y 1920x1088; 720p ~8.3 ms
    print("Wii U (H264DEC):", end=" ")
    notes = []
    for s in sps_set.values():
        if s["profile"] not in (66, 77, 100):
            notes.append(f"perfil {s['profile']} NO probado")
        if s["level"] > 42:
            notes.append(f"nivel {s['level'] / 10:g} > 4.2 (GreenU inicia el decodificador con 4.2)")
        if s["width"] > 1920 or s["height"] > 1088:
            notes.append("más grande que 1080p")
        if not s["frame_mbs_only"]:
            notes.append("entrelazado")
        if s.get("chroma", 1) != 1 or s.get("bit_depth", 8) != 8:
            notes.append("no es 4:2:0 de 8 bits")
    if slice_types.get("B"):
        notes.append("tiene cuadros B (más retraso)")
    print("; ".join(notes) if notes else "nada fuera de lo ya probado en la consola")


# ---------------------------------------------------------------- main

def app_id(v):
    if not v.isdigit():
        raise argparse.ArgumentTypeError(f"'{v}' no es un número de juego: usa el que da 'juegos', por ejemplo "
                                         f"--app 100013311 (Fortnite en Epic)")
    return v


def main():
    ap = argparse.ArgumentParser(description="UForce, fase 0: GeForce NOW en la Wii U")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("login", help="iniciar sesión con un código")
    j = sub.add_parser("juegos", help="juegos y su número (appId)")
    j.add_argument("--buscar")
    j.add_argument("--todos", action="store_true", help="todo el catálogo, no solo tu biblioteca")
    j.add_argument("--paginas", type=int, default=5)
    s = sub.add_parser("test", help="abrir una sesión, recibir el video y guardarlo")
    s.add_argument("--app", required=True, type=app_id, help="número del juego (de 'juegos')")
    s.add_argument("--preset", default="720p60", choices=list(PRESETS))
    s.add_argument("--segundos", type=int, default=60, help="segundos de video a guardar")
    s.add_argument("--espera", type=int, default=20, help="minutos máximos en la fila")
    s.add_argument("--carpeta", default=OUT_DIR, help="dónde guardar el video y los SDP")
    s.add_argument("--h264", help="archivo del video (por omisión en --carpeta)")
    s.add_argument("--remb", action="store_true",
                   help="decirle al servidor cada segundo (REMB) que aguantamos el tope del preset")
    s.add_argument("--verbose", action="store_true")
    for k in ("w", "h", "fps", "kbps"):
        s.add_argument("--" + k, type=int)
    e = sub.add_parser("sesiones", help="sesiones abiertas en tu cuenta")
    e.add_argument("--cerrar", action="store_true")
    z = sub.add_parser("analizar", help="analizar un archivo .h264")
    z.add_argument("archivo")
    z.add_argument("--fps", type=int, default=60)
    a = ap.parse_args()
    {"login": cmd_login, "juegos": cmd_juegos, "test": cmd_test, "sesiones": cmd_sesiones,
     "analizar": lambda a: analyze(a.archivo, a.fps)}[a.cmd](a)


if __name__ == "__main__":
    main()
