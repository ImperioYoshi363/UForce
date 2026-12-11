"""Prueba de la fase 2 de UForce en la PC: corre tools/pc/prueba_partida.exe (gfn.c, partida.c, ws.c, stream.c y
rtc/ de la consola tal cual) contra un NVIDIA falso local y revisa lo que la app manda y lo que muestra. No se
conecta a nada fuera de esta PC.

- login, serverInfo y biblioteca: el falso de la fase 1 (probar_fase1.py)
- CloudMatch: sesiones viejas, crear (un 503 primero), la fila con un anuncio, la preparacion, el servidor listo y
  el DELETE al final
- senalizacion NVST (WebSocket): peer_info, acks, latidos, ping, la oferta en dos fragmentos al estilo NVIDIA (sin
  candidatos, 0.0.0.0, perfil High) y los candidatos del servidor despues, por peer_msg (uno antes de la respuesta)
- streamer (aiortc): manda la captura real de GeForce NOW (con el AUD al final de cada cuadro), tira el 2 % de los
  paquetes de video para que se pidan por NACK y lleguen por RTX, y lleva el numero transport-cc de cada paquete para
  revisar la retroalimentacion que manda la app (el formato, que lo que dice que llego si se mando y las horas)
- fase 3: el sonido (Opus estereo: 440 Hz a la izquierda y 880 Hz a la derecha, que la app graba en un WAV), el
  saludo por input_channel_v1 (0e 02 03 00) y lo que la app manda por ahi (latidos y el estado del control, version 3,
  con la secuencia de prueba de prueba_partida.c) y ordenes de vibracion en las formas que se conocen, que (como
  el servidor de verdad, segun CloudNow) solo salen si la app dijo que el control vibra (tipo 13 = 1)
- fase 4: avisos del tiempo por control_channel (timerNotification en sus dos formas y SESSION_LENGTH_TIMER) y la
  conexion que se cae a media partida, que no se reconecta (NVIDIA cerraria la sesion 180 s despues): el video deja
  de llegar (la app espera y termina), la red de la app se corta 10 s (el video vuelve solo), NVIDIA suelta a la
  app que no habla (cierra la senalizacion: termina), el servidor termina la partida (exitMessage) o cierra la
  conexion sin avisar

  python -I tools/pc/probar_fase2.py [VIDEO.h264]        (antes: bash tools/pc/build.sh)
"""
import asyncio
import base64
import glob
import hashlib
import json
import math
import os
import random
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import wave
from fractions import Fraction
from http.server import ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

import av
from aiortc import RTCConfiguration, RTCPeerConnection, RTCSessionDescription, rtcrtpsender
from aiortc import codecs as aicodecs
from aiortc.mediastreams import MediaStreamTrack
from aiortc.rtcrtpparameters import RTCRtpHeaderExtensionParameters
from aiortc.rtp import RTCP_PSFB_APP, RtcpPacket, RtcpPsfbPacket, RtpPacket, is_rtcp, unpack_remb_fci

AQUI = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, AQUI)
import probar_fase1 as f1  # noqa: E402  (el login, serverInfo y la biblioteca falsos)

EXE = os.path.join(AQUI, "prueba_partida.exe")
VIDEOS = sorted(glob.glob(os.path.join(AQUI, "..", "..", "videos", "gfn_*.h264")))
VIDEO = sys.argv[1] if len(sys.argv) > 1 else (VIDEOS[-1] if VIDEOS else "")
KBPS = 10000      # PARTIDA_KBPS (sin ajustes.txt)
PERDIDA = 0.02    # paquetes de video que el streamer "pierde" (la primera vez que salen)
URI_TWCC = "http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"

# aiortc guarda solo 128 paquetes para reenviar; libwebrtc (el servidor) miles
rtcrtpsender.RTP_HISTORY_SIZE = 4096
# el streamer ofrece transport-cc en el video y en el sonido, como NVIDIA
aicodecs.HEADER_EXTENSIONS["video"].append(RTCRtpHeaderExtensionParameters(id=5, uri=URI_TWCC))
aicodecs.HEADER_EXTENSIONS["audio"].append(RTCRtpHeaderExtensionParameters(id=5, uri=URI_TWCC))

# input_channel_v1 (ver wiiu/uforce/source/entrada.h)
SALUDO = bytes.fromhex("0e020300")
LATIDO = bytes.fromhex("02000000")
SALUDO_TRAS = 0.3   # el saludo sale un poco despues de abrir el canal: antes la app no debe mandar nada
# (mensaje, (motor grande, motor chico) que la app debe entregar, o None si no es vibracion)
VIBRACIONES = [
    (bytes.fromhex("0b01" "0100" "0600" "0000" "3412" "7856"), (0x5678, 0x1234)),
    (bytes.fromhex("24010203"), None),
    (bytes.fromhex("22" "0b010000" "0100" "0600" "0000" "ffff" "0080"), (0x8000, 0xFFFF)),
    (bytes.fromhex("22" "11000000" "06" "0000" "05" "00" "0000" "40" "c0"), (0xC000, 0x4000)),
    (bytes.fromhex("0100" "0600" "0000" "0000" "0000"), (0, 0)),
]
# la secuencia de mando_de_prueba (prueba_partida.c): botones, LT, RT, lx, ly, rx, ry
MANDO_1 = (0x1000, 0, 255, 16000, -8000, 0, 0)
MANDO_2 = (0x2000 | 0x8000 | 0x0001, 255, 0, 0, 0, -12000, 20000)
SUELTO = (0, 0, 0, 0, 0, 0, 0)


# control_channel: los avisos del tiempo en las dos formas que se conocen y SESSION_LENGTH_TIMER (dos veces: la app
# anota solo el primero). La forma de SESSION_LENGTH_TIMER es la real (consola, 10 dic 2026): customMessage -> data ->
# messageType, tracingData y timerData; lo que va dentro de timerData todavia no se sabe (aqui, inventado, con un
# objeto adentro y una lista de objetos para revisar que el resumen entra en ellos)
def largo(falta_ms):
    # como el de la consola (10 dic 2026)
    return json.dumps({"customMessage": json.dumps({
        "messageType": "SESSION_LENGTH_TIMER", "messageRecipient": "GFN_CLIENT_UI",
        "data": json.dumps({"messageType": "SESSION_LENGTH_TIMER", "tracingData": {"traceId": "f" * 32},
                            "timerData": {"timerType": "DEFAULT", "presentDurationMS": 0,
                                          "beforeEventMS": falta_ms}})})})


AVISOS = [json.dumps({"timerNotification": {"code": 1, "secondsLeft": 300}}),
          json.dumps({"type": "timerNotification", "code": 6, "secondsLeft": 45}),
          largo(3599892), largo(250500)]
SESION_LARGO = ["stream: SESSION_LENGTH_TIMER: messageType=SESSION_LENGTH_TIMER, timerData.timerType=DEFAULT, "
                "timerData.presentDurationMS=0, timerData.beforeEventMS=3599892",
                "stream: SESSION_LENGTH_TIMER 2: DEFAULT, beforeEventMS 250500, presentDurationMS 0"]


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect(("192.0.2.1", 9))  # UDP connect no manda nada
    ip = s.getsockname()[0]
    s.close()
    return ip


IP = lan_ip()
WS_PORT = None
LOOP = None
CASO = {}   # el caso que corre
VIO = {}    # lo que vieron CloudMatch, la senalizacion y el streamer en esta corrida
CANDADO = threading.Lock()


def nuevo_caso(caso):
    CASO.clear()
    CASO.update(caso)
    VIO.clear()
    VIO.update(posts=[], gets_lista=0, polls=0, puts=[], deletes=[], cid=set(), ws=0, ws_t0=None, acks=set(),
               pong=False, hb=0, peer_info_v2=None, respuesta=None, nvst=None, cand_cliente=[], canales=[],
               remb=[], twcc=[], tw_enviados={}, tw_seq=0, tirados=set(), rtx_salidos=0, pt_video=None,
               ssrc_video=None, problemas=[], fin_ws=None, oferta=None, entrada=[], entrada_otros=[],
               t_saludo=None, resumes=[], sign_ins=[], cortado=None, gets_jugando=[], senal_cerrada=None,
               cierres=[], despedidas=[])


def mal(que):
    VIO["problemas"].append(que)


# ---------------------------------------------------------------- transport-cc del streamer

_serializar = RtpPacket.serialize


def serializar_con_twcc(self, extensions_map=None):
    """Cada paquete de video (tambien los RTX) lleva el siguiente numero transport-cc, como libwebrtc."""
    if extensions_map is None:
        return _serializar(self)
    ids = extensions_map._HeaderExtensionsMap__ids
    if ids.transport_sequence_number is not None and VIO:
        with CANDADO:
            s = VIO["tw_seq"]
            VIO["tw_seq"] = s + 1
            VIO["tw_enviados"][s & 0xFFFF] = (time.monotonic(), self.sequence_number, self.payload_type)
        self.extensions.transport_sequence_number = s & 0xFFFF
    return _serializar(self, extensions_map)


RtpPacket.serialize = serializar_con_twcc

_leer_rtcp = RtcpPacket.parse.__func__


def leer_rtcp(cls, data):
    """Aparta la retroalimentacion transport-cc (RTPFB 15) para revisarla; aiortc no la entiende."""
    pos, resto = 0, b""
    while pos + 4 <= len(data):
        largo = (struct.unpack("!H", data[pos + 2:pos + 4])[0] + 1) * 4
        p = data[pos:pos + largo]
        if p[1] == 205 and p[0] & 0x1F == 15:
            if VIO:
                VIO["twcc"].append((time.monotonic(), p))
        else:
            resto += p
        pos += largo
    return _leer_rtcp(cls, resto) if resto else []


RtcpPacket.parse = classmethod(leer_rtcp)


def twcc_decodificar(p):
    """Un paquete RTPFB 15 -> dict, o un texto con lo que tiene mal."""
    if len(p) < 20 or p[0] >> 6 != 2:
        return "cabecera"
    n = len(p)
    if p[0] & 0x20:
        if not p[-1] or p[-1] > n - 20:
            return "relleno"
        n -= p[-1]
    ssrc_m = struct.unpack("!I", p[8:12])[0]
    base, cuenta = struct.unpack("!HH", p[12:16])
    ref = int.from_bytes(p[16:19], "big")
    if ref & 0x800000:
        ref -= 1 << 24
    fbn = p[19]
    pos, sim = 20, []
    while len(sim) < cuenta:
        if pos + 2 > n:
            return "faltan pedazos"
        c = struct.unpack("!H", p[pos:pos + 2])[0]
        pos += 2
        if not c & 0x8000:
            sim += [(c >> 13) & 3] * (c & 0x1FFF)
        elif not c & 0x4000:
            sim += [(c >> (13 - k)) & 1 for k in range(14)]
        else:
            sim += [(c >> (12 - 2 * k)) & 3 for k in range(7)]
    sim = sim[:cuenta]
    deltas = []
    for s in sim:
        if s == 1:
            deltas.append(p[pos])
            pos += 1
        elif s == 2:
            deltas.append(struct.unpack("!h", p[pos:pos + 2])[0])
            pos += 2
        elif s == 3:
            return "simbolo 3"
        if pos > n:
            return "faltan deltas"
    if (pos + 3) // 4 * 4 != len(p) or n != pos:
        return f"largo: termina en {pos} de {n} (paquete de {len(p)})"
    # hora de llegada de cada uno (ms): la de referencia en pasos de 64 ms y los deltas de 250 us
    t = ref * 64.0
    llegadas, k = {}, 0
    for i, s in enumerate(sim):
        if s in (1, 2):
            t += deltas[k] * 0.25
            k += 1
            llegadas[(base + i) & 0xFFFF] = t
    return {"ssrc": ssrc_m, "base": base, "cuenta": cuenta, "fbn": fbn, "llegadas": llegadas}


# ---------------------------------------------------------------- CloudMatch falso

SID = "abc"
UUID = re.compile(r"[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}$")


def sesion(status, paso=1, lugar=0, anuncios=False, lista=False):
    s = {"sessionId": SID, "status": status,
         "seatSetupInfo": {"queuePosition": lugar, "seatSetupEta": 60000, "seatSetupStep": paso}}
    if lista:
        # como la respuesta real (2026-12-08): la resolucion en monitorSettings, la zona en customHumanReadableLabels
        s.update({"monitorSettings": [{"monitorId": 0, "widthInPixels": 1280, "heightInPixels": 720,
                                       "framesPerSecond": 60}],
                  "customHumanReadableLabels": {"zone": "NP-FALSA-01", "metroRegion": "Local"}, "gpuType": "falsa",
                  "connectionInfo": [{"usage": 14, "ip": IP, "port": 443,
                                      "resourcePath": f"ws://{IP}:{WS_PORT}/nvst/"}],
                  "iceServerConfiguration": {"iceServers": []},
                  # campos que tambien trae la sesion real (lo de adentro, inventado)
                  "sessionControlInfo": {"maxSessionSec": 3600, "politica": {"nombre": "FREE"}},
                  "userIdleWarningTimeoutInMs": 900000})
    else:
        s["connectionInfo"] = [{"usage": 14, "ip": ".cloudmatchbeta.nvidiagrid.net", "port": 443,
                                "resourcePath": "/nvst/"}]
        if anuncios:
            s.update({"sessionAdsRequired": True, "sessionAds": [{"adId": "ad-1", "adLengthInSeconds": 30}]})
    return {"requestStatus": {"statusCode": 1}, "session": s}


class Falso2(f1.Falso):
    def do_GET(self):
        if self.path.startswith("/cloudmatch/v2/session"):
            return self.sesion(b"")
        return super().do_GET()

    def do_POST(self):
        n = int(self.headers.get("Content-Length") or 0)
        cuerpo = self.rfile.read(n)
        if self.path.startswith("/cloudmatch/v2/session"):
            return self.sesion(cuerpo)
        return self.atender(cuerpo)

    def do_PUT(self):
        n = int(self.headers.get("Content-Length") or 0)
        return self.sesion(self.rfile.read(n))

    def do_DELETE(self):
        return self.sesion(b"")

    def sesion(self, cuerpo):
        e = f1.ESTADO
        with e.lock:
            e.peticiones.append((self.command, self.path, dict(self.headers), cuerpo))
            h = self.headers
            u = urlsplit(self.path)
            que = f"{self.command} {u.path}"
            if h.get("Authorization") != f"GFNJWT {e.idt}":
                mal(f"{que}: sin GFNJWT id_token")
            for k, v in {"nv-client-type": "BROWSER", "nv-client-streamer": "WEBRTC", "nv-browser-type": "CHROME",
                         "nv-client-version": "2.0.89.154", "Origin": "https://play.geforcenow.com"}.items():
                if h.get(k) != v:
                    mal(f"{que}: {k}={h.get(k)!r}")
            if not re.fullmatch(r"[0-9a-f]{32}", h.get("x-device-id") or ""):
                mal(f"{que}: x-device-id {h.get('x-device-id')!r}")
            if "Chrome/" not in (h.get("User-Agent") or ""):
                mal(f"{que}: User-Agent sin Chrome")
            cid = h.get("nv-client-id") or ""
            if not UUID.match(cid):
                mal(f"{que}: nv-client-id {cid!r}")
            VIO["cid"].add(cid)

            if self.command == "GET" and u.path == "/cloudmatch/v2/session":
                VIO["gets_lista"] += 1
                viejas = [{"sessionId": "viejo", "status": 2}, {"sessionId": "cerrada", "status": 4}]
                return self.responder(200, {"requestStatus": {"statusCode": 1},
                                            "sessions": viejas if VIO["gets_lista"] == 1 else []})
            if self.command == "POST" and u.path == "/cloudmatch/v2/session":
                VIO["posts"].append(time.monotonic())
                q = parse_qs(u.query)
                try:
                    d = json.loads(cuerpo)["sessionRequestData"]
                except Exception as x:  # noqa: BLE001
                    mal(f"crear: el cuerpo no es JSON ({x})")
                    return self.responder(400, {})
                mon = (d.get("clientRequestMonitorSettings") or [{}])[0]
                if d.get("appId") != CASO["app"]:
                    mal(f"crear: appId {d.get('appId')!r}")
                if (mon.get("widthInPixels"), mon.get("heightInPixels"), mon.get("framesPerSecond")) != (1280, 720, 60):
                    mal(f"crear: monitor {mon}")
                if d.get("clientPlatformName") != "browser" or d.get("deviceHashId") != h.get("x-device-id"):
                    mal("crear: clientPlatformName o deviceHashId")
                if q.get("languageCode") != ["es_MX"] or q.get("keyboardLayout") != ["us"]:
                    mal(f"crear: {u.query}")
                if "viejo" not in VIO["deletes"] or "cerrada" in VIO["deletes"]:
                    mal(f"crear: sesiones viejas {VIO['deletes']}")
                if len(VIO["posts"]) == 1:
                    return self.responder(503, {"requestStatus": {"statusCode": 0}})  # se reintenta
                return self.responder(200, sesion(1, 1, 5, anuncios=True))
            if self.command == "GET" and u.path == f"/cloudmatch/v2/session/{SID}" and VIO["ws"]:
                # ya se esta jugando: la app no deberia preguntar por la sesion (ya no reconecta)
                VIO["gets_jugando"].append(time.monotonic())
                return self.responder(200, sesion(3, lista=True))
            if self.command == "GET" and u.path == f"/cloudmatch/v2/session/{SID}":
                VIO["polls"] += 1
                n = VIO["polls"]
                if CASO.get("modo") == "cancelar" or n <= 1:
                    return self.responder(200, sesion(1, 1, 5, anuncios=True))
                if n == 2:
                    return self.responder(200, sesion(1, 1, 3, anuncios=True))  # el mismo anuncio: no se repite
                if n == 3:
                    return self.responder(200, sesion(1, 2, 2))  # preparando: queuePosition no es la fila
                return self.responder(200, sesion(2, lista=True))
            if self.command == "PUT" and u.path == f"/cloudmatch/v2/session/{SID}":
                try:
                    b = json.loads(cuerpo)
                except Exception:  # noqa: BLE001
                    b = {}
                if b.get("action") == 2:
                    VIO["resumes"].append(b)  # RESUME: la app ya no lo manda
                    return self.responder(200, sesion(6))
                VIO["puts"].append(b)
                a = (b.get("adUpdates") or [{}])[0]
                if b.get("action") != 6 or a.get("adId") != "ad-1" or a.get("adAction") != 5:
                    mal(f"anuncio: {b}")
                return self.responder(200, sesion(1, 1, 5))
            if self.command == "DELETE" and u.path.startswith("/cloudmatch/v2/session/"):
                VIO["deletes"].append(u.path.rsplit("/", 1)[-1])
                if u.path.rsplit("/", 1)[-1] == SID:
                    VIO["t_borrada"] = time.monotonic()  # la de la partida (no las viejas del principio)
                return self.responder(200, {"requestStatus": {"statusCode": 1}})
            mal(f"ruta desconocida {que}")
            return self.responder(404, {})


# ---------------------------------------------------------------- senalizacion y streamer falsos

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def cuadro_ws(op, payload, fin=True):
    n = len(payload)
    h = bytearray([(0x80 if fin else 0) | op])
    if n < 126:
        h.append(n)
    elif n < 65536:
        h.append(126)
        h += struct.pack(">H", n)
    else:
        h.append(127)
        h += struct.pack(">Q", n)
    return bytes(h) + payload


async def leer_cuadro_ws(r):
    b0, b1 = await r.readexactly(2)
    n = b1 & 0x7F
    if n == 126:
        n = struct.unpack(">H", await r.readexactly(2))[0]
    elif n == 127:
        n = struct.unpack(">Q", await r.readexactly(8))[0]
    if not b1 & 0x80:
        raise ValueError("el cliente mando un cuadro sin mascara")
    mask = await r.readexactly(4)
    data = bytes(x ^ mask[i & 3] for i, x in enumerate(await r.readexactly(n)))
    return b0 & 0x0F, data


def leer_aus(ruta, limite=1800):
    """Unidades de acceso como las manda NVIDIA: el AUD (tipo 9) va al final de cada cuadro."""
    data = open(ruta, "rb").read()
    pos = [m.start() for m in re.finditer(b"\x00\x00\x01", data)]
    aus, cur = [], b""
    for k, s in enumerate(pos):
        nal = data[s + 3:(pos[k + 1] if k + 1 < len(pos) else len(data))].rstrip(b"\x00")
        if not nal:
            continue
        if nal[0] & 0x1F == 9 and aus and not cur:
            aus[-1] += b"\x00\x00\x00\x01" + nal
            continue
        cur += b"\x00\x00\x00\x01" + nal
        if nal[0] & 0x1F in (1, 5):
            aus.append(cur)
            cur = b""
            if len(aus) >= limite:
                break
    return aus


class Pista(MediaStreamTrack):
    kind = "video"

    def __init__(self, aus):
        super().__init__()
        self.aus, self.i, self.t0 = aus, 0, None

    async def recv(self):
        self.t0 = self.t0 or time.time()
        espera = self.t0 + self.i / 60 - time.time()
        if espera > 0:
            await asyncio.sleep(espera)
        p = av.Packet(self.aus[self.i % len(self.aus)])
        p.pts, p.time_base = self.i * 1500, Fraction(1, 90000)
        self.i += 1
        return p


class PistaAudio(MediaStreamTrack):
    """El sonido del juego: 440 Hz a la izquierda y 880 Hz a la derecha, en cuadros de 20 ms."""
    kind = "audio"
    UN_SEGUNDO = b"".join(struct.pack("<hh", int(8000 * math.sin(2 * math.pi * 440 * k / 48000)),
                                      int(8000 * math.sin(2 * math.pi * 880 * k / 48000))) for k in range(48000))

    def __init__(self):
        super().__init__()
        self.i, self.t0 = 0, None

    async def recv(self):
        self.t0 = self.t0 or time.time()
        espera = self.t0 + self.i * 0.02 - time.time()
        if espera > 0:
            await asyncio.sleep(espera)
        k = (self.i % 50) * 960 * 4
        f = av.AudioFrame(format="s16", layout="stereo", samples=960)
        f.planes[0].update(self.UN_SEGUNDO[k:k + 960 * 4])
        f.sample_rate = 48000
        f.pts, f.time_base = self.i * 960, Fraction(1, 48000)
        self.i += 1
        return f


def es_haptica(m):
    """El aviso "el control vibra" de la version 3: 23, la hora, 22, el tipo 13 y un 1 (big endian)."""
    return isinstance(m, bytes) and len(m) == 16 and m[0] == 0x23 and m[9] == 0x22 \
        and m[10:16] == bytes.fromhex("0d0000000001")


async def entrada_falsa(ch):
    """input_channel_v1 del lado del servidor: el saludo y, a los 3 s, las ordenes de vibracion, solo si la app
    dijo que el control vibra (como el servidor de verdad)."""
    await asyncio.sleep(SALUDO_TRAS)
    VIO["t_saludo"] = time.monotonic()
    ch.send(SALUDO)
    await asyncio.sleep(3.0)
    if not any(es_haptica(m) for _, m in VIO["entrada"]):
        print("[falso] la app no dijo que el control vibra: no se manda vibracion", flush=True)
        return
    for m, _ in VIBRACIONES:
        if ch.readyState != "open":
            return
        ch.send(m)
        await asyncio.sleep(0.3)


def al_estilo_nvidia(sdp):
    """ice/fingerprint/setup a nivel de sesion, c=0.0.0.0, m= con el puerto 47998, sin candidatos (llegan aparte) y
    H.264 anunciado como High (640c1f). Devuelve la oferta, los perfiles originales y los candidatos."""
    lineas = sdp.split("\r\n")
    comunes = ("a=ice-ufrag:", "a=ice-pwd:", "a=fingerprint:", "a=setup:")
    primera_m = next(i for i, l in enumerate(lineas) if l.startswith("m="))
    sesion_ = []
    for l in lineas:
        if l.startswith(comunes) and not any(x.startswith(l.split(":")[0] + ":") for x in sesion_):
            sesion_.append(l)
    cuerpo, orig, cands = [], {}, []
    for l in lineas[primera_m:]:
        if l.startswith(comunes) or l == "a=end-of-candidates":
            continue
        if l.startswith("a=candidate:"):
            if l[2:] not in cands:
                cands.append(l[2:])
            continue
        if l.startswith("m="):
            f = l.split(" ")
            f[1] = "47998"
            l = " ".join(f)
        if l.startswith("c=IN IP4 "):
            l = "c=IN IP4 0.0.0.0"
        m = re.match(r"a=fmtp:(\d+) .*profile-level-id=([0-9a-fA-F]{6})", l)
        if m:
            orig[m.group(1)] = m.group(2)
            l = l.replace(m.group(2), "640c1f")
        cuerpo.append(l)
    return "\r\n".join(lineas[:primera_m] + sesion_ + cuerpo), orig, cands


def seccion(sdp, tipo, n=0):
    """El texto de la n-esima seccion m=tipo."""
    partes = re.split(r"\r\n(?=m=)", sdp)
    xs = [p for p in partes if p.startswith(f"m={tipo} ")]
    return xs[n] if len(xs) > n else ""


async def sesion_ws(reader, writer):
    VIO["ws"] += 1
    numero = VIO["ws"]
    VIO["ws_t0"] = time.monotonic()
    cabeza = (await reader.readuntil(b"\r\n\r\n")).decode()
    pedido = cabeza.split("\r\n")[0]
    cab = {l.split(":", 1)[0].strip().lower(): l.split(":", 1)[1].strip()
           for l in cabeza.split("\r\n")[1:] if ":" in l}
    url = urlsplit(pedido.split(" ")[1])
    q = parse_qs(url.query)
    if url.path != "/nvst/sign_in" or q.get("version") != ["3.0"] or q.get("peer_role") != ["1"] \
            or q.get("pairing_id") != [SID] or not re.fullmatch(r"peer-\d+", (q.get("peer_id") or [""])[0]):
        mal(f"sign_in: {pedido}")
    VIO["sign_ins"].append((q.get("peer_id", [""])[0], q.get("reconnect", [None])[0]))
    if cab.get("sec-websocket-protocol") != f"x-nv-sessionid.{SID}":
        mal(f"Sec-WebSocket-Protocol {cab.get('sec-websocket-protocol')!r}")
    if cab.get("origin") != "https://play.geforcenow.com" or "Chrome/" not in cab.get("user-agent", ""):
        mal("Origin o User-Agent de la senalizacion")
    if cab.get("host") != f"{IP}:{WS_PORT}":
        mal(f"Host {cab.get('host')!r}")
    acepto = base64.b64encode(hashlib.sha1((cab["sec-websocket-key"] + GUID).encode()).digest()).decode()
    writer.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Accept: {acepto}\r\nSec-WebSocket-Protocol: x-nv-sessionid.{SID}\r\n\r\n").encode())
    peer = q["peer_id"][0]
    ackid = [0]

    def mandar(obj, partido=False, con_ack=False):
        if con_ack:
            ackid[0] += 1
            obj = dict(obj, ackid=ackid[0])
        raw = json.dumps(obj).encode()
        if partido:
            writer.write(cuadro_ws(1, raw[:100], fin=False) + cuadro_ws(0, raw[100:]))
        else:
            writer.write(cuadro_ws(1, raw))

    def peer_msg(msg, partido=False):
        mandar({"peer_msg": {"from": 1, "to": 2, "msg": msg}}, partido=partido, con_ack=True)

    mandar({"peer_info": {"id": 2, "name": peer, "peer_role": 1, "version": 3, "signalingVersion": "3.0"}})
    mandar({"peer_info": {"id": 1, "name": "OneSdkServer-falso", "peer_role": 0, "version": 3,
                          "signalingVersion": "3.0"}}, con_ack=True)
    writer.write(cuadro_ws(9, b"hola"))

    pc = None
    cands = []
    latidos = None
    mudo = [False]  # la conexion se "cayo": no sale nada mas por ella

    async def latir():
        while True:
            await asyncio.sleep(2)
            mandar({"hb": 1})

    latidos = asyncio.ensure_future(latir())
    tareas = []
    sin_oferta = CASO.get("sin_oferta")
    if not sin_oferta:
        pc = RTCPeerConnection(RTCConfiguration(iceServers=[]))
        pc.addTransceiver(PistaAudio(), direction="sendonly")  # el sonido del juego
        emisor = pc.addTrack(Pista(leer_aus(VIDEO)))
        cerrando = [False]  # el que cierra es el falso (no la app)

        # con BUNDLE el transporte que se usa no es el del emisor: se mira la conexion entera (aiortc la cierra sola
        # cuando el otro lado cierra su DTLS con close_notify)
        @pc.on("connectionstatechange")
        def al_estado():
            if pc.connectionState == "closed" and not cerrando[0]:
                VIO["despedidas"].append(numero)  # la app se despidio por DTLS
        ctrl = pc.createDataChannel("control_channel")
        pc.addTransceiver("audio", direction="recvonly")  # el microfono: la app lo deja inactivo
        recibir_rtcp = emisor._handle_rtcp_packet

        async def al_rtcp(p):
            if isinstance(p, RtcpPsfbPacket) and p.fmt == RTCP_PSFB_APP:
                bps, ssrcs = unpack_remb_fci(p.fci)
                VIO["remb"].append((bps, emisor._ssrc in ssrcs))
            return await recibir_rtcp(p)
        emisor._handle_rtcp_packet = al_rtcp

        @pc.on("datachannel")
        def al_canal(ch):
            VIO["canales"].append((ch.label, ch.id, ch.ordered, ch.maxPacketLifeTime, ch.maxRetransmits))
            if ch.label == "input_channel_v1":
                ch.on("message", lambda m: VIO["entrada"].append((time.monotonic(), m)))
                tareas.append(asyncio.ensure_future(entrada_falsa(ch)))
            else:
                ch.on("message", lambda m, etiqueta=ch.label: VIO["entrada_otros"].append((etiqueta, m)))

        @pc.on("connectionstatechange")
        def _():
            print(f"[falso] streamer: {pc.connectionState}", flush=True)

        await pc.setLocalDescription(await pc.createOffer())
        oferta, orig, cands = al_estilo_nvidia(pc.localDescription.sdp)
        VIO["oferta"] = oferta
        VIO["ssrc_video"] = emisor._ssrc
        if cands:  # uno antes de la oferta: la app lo guarda hasta tener la conexion
            peer_msg(json.dumps({"candidate": cands[0], "sdpMid": "0", "sdpMLineIndex": 0}))
        # la oferta en dos fragmentos de WebSocket
        peer_msg(json.dumps({"type": "offer", "sdp": oferta, "nvstSdp": "v=0\r\na=general.falso:1\r\n"}),
                 partido=True)
    try:
        while True:
            op, data = await leer_cuadro_ws(reader)
            if op == 8:
                VIO["fin_ws"] = "close"
                VIO["cierres"].append(numero)
                break
            if op == 10:
                VIO["pong"] = True
                continue
            if op != 1:
                continue
            m = json.loads(data)
            if "ack" in m:
                VIO["acks"].add(m["ack"])
            if "hb" in m:
                VIO["hb"] += 1
            pi = m.get("peer_info")
            if pi and pi.get("version") == 2:
                VIO["peer_info_v2"] = (time.monotonic() - VIO["ws_t0"], pi)
                if "ackid" in m:
                    mandar({"ack": m["ackid"]})
            pm = m.get("peer_msg")
            if not pm:
                continue
            if "ackid" in m:
                mandar({"ack": m["ackid"]})
            if pm.get("from") != 2 or pm.get("to") != 1:
                mal(f"peer_msg de {pm.get('from')} a {pm.get('to')}")
            p = json.loads(pm["msg"])
            if p.get("type") == "answer":
                VIO["respuesta"] = p["sdp"]
                VIO["nvst"] = p.get("nvstSdp") or ""
                resp = p["sdp"]
                for pt, pl in orig.items():  # NVIDIA "acepta" High; el aiortc de aqui necesita su perfil
                    resp = re.sub(rf"(a=fmtp:{pt} .*profile-level-id=)640c1f", rf"\g<1>{pl}", resp)
                await pc.setRemoteDescription(RTCSessionDescription(resp, "answer"))
                mv = re.search(r"m=video \d+ \S+ (\d+)(?: (\d+))?", resp)
                VIO["pt_video"] = int(mv.group(1))
                trans = emisor.transport
                mandar_rtp = trans._send_rtp
                azar = random.Random(7)

                async def mandar_con_perdida(data):
                    if mudo[0]:
                        return
                    if not is_rtcp(data):
                        pt = data[1] & 0x7F
                        if pt == VIO["pt_video"] and azar.random() < PERDIDA:
                            VIO["tirados"].add(struct.unpack("!H", data[2:4])[0])
                            return
                        if pt != VIO["pt_video"] and mv.group(2) and pt == int(mv.group(2)):
                            VIO["rtx_salidos"] += 1
                    await mandar_rtp(data)
                trans._send_rtp = mandar_con_perdida
                for c in cands[1:]:
                    peer_msg(json.dumps({"candidate": c, "sdpMid": "0", "sdpMLineIndex": 0}))
                if CASO.get("avisos") and numero == 1:
                    async def avisar():
                        while ctrl.readyState != "open":
                            await asyncio.sleep(0.1)
                        await asyncio.sleep(1.0)
                        for m in AVISOS:
                            ctrl.send(m)
                            await asyncio.sleep(0.2)
                    tareas.append(asyncio.ensure_future(avisar()))
                if CASO.get("cierra_senal_tras"):
                    async def soltar_app():
                        # como NVIDIA: si la app deja de hablar (ni el control por input_channel_v1) tanto, suelta
                        # al jugador: cierra la senalizacion y la conexion (consola, 10 dic 2026: a los 16 s)
                        while not VIO["entrada"]:
                            await asyncio.sleep(0.1)
                        while time.monotonic() - VIO["entrada"][-1][0] < CASO["cierra_senal_tras"]:
                            await asyncio.sleep(0.1)
                        print("[falso] NVIDIA: la app no habla: cierra la senalizacion y la conexion", flush=True)
                        VIO["senal_cerrada"] = time.monotonic()
                        await pc.close()
                        writer.close()
                    tareas.append(asyncio.ensure_future(soltar_app()))
                if CASO.get("corte_tras") and numero == 1:
                    async def cortar():
                        await asyncio.sleep(CASO["corte_tras"])
                        if CASO["corte"] == "fin":
                            ctrl.send(json.dumps({"exitMessage": {"code": 0, "reason": "falso"}}))
                            await asyncio.sleep(0.3)
                        VIO["cortado"] = time.monotonic()
                        if CASO["corte"] == "mudo":
                            # como el Wi-Fi que se cae: el video y el sonido dejan de llegar, sin aviso
                            print("[falso] streamer: deja de mandar (la conexion se cayo)", flush=True)
                            mudo[0] = True
                            return
                        print("[falso] streamer: cierra la conexion", flush=True)
                        await pc.close()
                        writer.close()
                    tareas.append(asyncio.ensure_future(cortar()))
                if CASO.get("bye_tras"):
                    async def adios():
                        await asyncio.sleep(CASO["bye_tras"])
                        print("[falso] streamer: BYE", flush=True)
                        peer_msg("BYE")
                    tareas.append(asyncio.ensure_future(adios()))
            elif "candidate" in p:
                VIO["cand_cliente"].append(p)
    except (asyncio.IncompleteReadError, ConnectionError) as x:
        VIO["fin_ws"] = VIO["fin_ws"] or type(x).__name__
    latidos.cancel()
    for t in tareas:
        t.cancel()
    if pc:
        if CASO.get("corte") == "mudo":
            await asyncio.sleep(1.0)  # que llegue la despedida de la conexion vieja, si la app la manda
        cerrando[0] = True
        await pc.close()
    writer.close()


async def arrancar_ws():
    global WS_PORT
    srv = await asyncio.start_server(sesion_ws, IP, 0)
    WS_PORT = srv.sockets[0].getsockname()[1]
    return srv


def hilo_asyncio(listo):
    global LOOP
    LOOP = asyncio.new_event_loop()
    asyncio.set_event_loop(LOOP)
    LOOP.run_until_complete(arrancar_ws())
    listo.set()
    LOOP.run_forever()


# ---------------------------------------------------------------- casos

TOTAL = [0, 0]


def revisar(nombre, ok, detalle=""):
    TOTAL[1] += 1
    TOTAL[0] += bool(ok)
    print(f"  [{'ok' if ok else 'MAL'}] {nombre}" + (f"  ({detalle})" if detalle and not ok else ""))


def correr(base, carpeta, caso, juego, modo, *args):
    f1.ESTADO = f1.Estado({})
    nuevo_caso(dict(caso, modo=modo))
    t0 = time.monotonic()
    # UFORCE_SOLO_LOCAL: plat_pc.c no resuelve nombres de afuera (la app no le pregunta al STUN de Google)
    entorno = dict(os.environ, PATH=f1.UCRT64 + os.pathsep + os.environ.get("PATH", ""), UFORCE_SOLO_LOCAL="1")
    # sin video y con la senalizacion abierta, la app espera hasta 20 s a que vuelva solo; en la prueba, 8 s
    entorno.setdefault("UFORCE_ESPERA_VUELTA_MS", "8000")
    p = subprocess.run([EXE, base, carpeta, juego, modo, *args], capture_output=True, timeout=240, env=entorno)
    out = p.stdout.decode("utf-8", "replace")
    err = p.stderr.decode("utf-8", "replace")
    time.sleep(0.5)  # que el streamer termine de cerrar
    # UFORCE_REGISTROS=carpeta: guarda lo que imprimio la app en cada caso (para ver que paso si algo falla)
    if os.environ.get("UFORCE_REGISTROS"):
        os.makedirs(os.environ["UFORCE_REGISTROS"], exist_ok=True)
        with open(os.path.join(os.environ["UFORCE_REGISTROS"], f"{modo}_{len(VIO['posts'])}_{int(t0)}.txt"), "w",
                  encoding="utf-8") as f:
            f.write(out + "\n==== stderr ====\n" + err)
    return p.returncode, out, err, time.monotonic() - t0


def lineas(out, prefijo):
    return [l for l in out.splitlines() if l.startswith(prefijo)]


def comunes(rc, out, err):
    e = f1.ESTADO
    revisar("termina con 0 y el hilo de red se cierra",
            rc == 0 and re.search(r"^FIN 0 \(hilo terminado\)", out, re.M), f"rc={rc} {out[-300:]!r}")
    problemas = e.problemas + VIO["problemas"]
    revisar("el NVIDIA falso no vio nada raro", not problemas, "; ".join(problemas[:5]))
    fuga = [s[:12] for s in e.secretos if s in out or s in err]
    revisar("ningun token en el registro", not fuga, str(fuga))
    revisar("un solo nv-client-id en la partida", len(VIO["cid"]) == 1, str(VIO["cid"]))


def pasos(err):
    """Los pasos de la partida, del registro (cambian mas rapido que lo que la prueba mira el estado)."""
    return re.findall(r"juego: ([A-Z][^\r\n]*\.\.\.)\r?$", err, re.M)


def decodificar(ruta):
    """Cuadros que PyAV decodifica de salida.h264, errores y AUDs que quedaron."""
    data = open(ruta, "rb").read() if os.path.exists(ruta) else b""
    auds = sum(1 for m in re.finditer(b"\x00\x00\x01", data) if m.end() < len(data) and data[m.end()] & 0x1F == 9)
    ctx = av.CodecContext.create("h264", "r")
    cuadros, errores = 0, 0
    for paquete in ctx.parse(data):
        try:
            cuadros += len(ctx.decode(paquete))
        except av.error.FFmpegError:
            errores += 1
    try:
        cuadros += len(ctx.decode(None))
    except av.error.FFmpegError:
        errores += 1
    return cuadros, errores, auds


def revisar_twcc():
    fbs = [(t, twcc_decodificar(p)) for t, p in VIO["twcc"]]
    malos = [d for _, d in fbs if isinstance(d, str)]
    revisar("transport-cc: llegan retroalimentaciones y todas se leen bien",
            len(fbs) >= 20 and not malos, f"{len(fbs)} paquetes, mal: {malos[:3]}")
    buenos = [d for _, d in fbs if isinstance(d, dict)]
    if not buenos:
        return
    revisar("transport-cc: del SSRC del video y con la cuenta de 1 en 1",
            all(d["ssrc"] == VIO["ssrc_video"] for d in buenos)
            and all((b["fbn"] - a["fbn"]) & 0xFF == 1 for a, b in zip(buenos, buenos[1:])),
            str([d["fbn"] for d in buenos[:8]]))
    # cada numero una sola vez: el siguiente empieza donde termino el anterior
    seguidos = all((b["base"] - a["base"]) & 0xFFFF == a["cuenta"] for a, b in zip(buenos, buenos[1:]))
    revisar("transport-cc: los tramos van seguidos, sin huecos ni repetidos", seguidos)
    llegados = {}
    for d in buenos:
        llegados.update(d["llegadas"])
    enviados = VIO["tw_enviados"]
    tirados_tw = {s for s, (_, seq, pt) in enviados.items() if pt == VIO["pt_video"] and seq in VIO["tirados"]}
    falsos = [s for s in llegados if s not in enviados or s in tirados_tw]
    revisar("transport-cc: lo que dice que llego si se mando (y nada de lo que se tiro)", not falsos,
            f"{len(falsos)} de {len(llegados)}: {falsos[:5]}")
    hasta = max(llegados) if llegados else 0
    cubiertos = [s for s in enviados if s <= hasta and s not in tirados_tw]
    vistos = sum(1 for s in cubiertos if s in llegados)
    revisar("transport-cc: reporta como llegados casi todos los que no se tiraron",
            cubiertos and vistos >= 0.97 * len(cubiertos), f"{vistos} de {len(cubiertos)}")
    # las horas: de un paquete al otro, lo mismo que tardo en salir (en localhost llega enseguida)
    comun = sorted(s for s in llegados if s in enviados)
    if len(comun) > 100:
        a, b = comun[10], comun[-10]
        span_llegada = llegados[b] - llegados[a]
        span_salida = (enviados[b][0] - enviados[a][0]) * 1000
        revisar("transport-cc: las horas de llegada cuadran con las de salida (±5 %)",
                abs(span_llegada - span_salida) <= max(50, 0.05 * span_salida),
                f"llegada {span_llegada:.0f} ms, salida {span_salida:.0f} ms")
        retrocesos = sum(1 for x, y in zip(comun, comun[1:]) if llegados[y] < llegados[x] - 2)
        revisar("transport-cc: horas en orden (sin saltos hacia atras)", retrocesos <= 2, str(retrocesos))


def leer_mando(m):
    """Un estado del control de la version 3 (50 bytes) -> (botones, LT, RT, lx, ly, rx, ry, hora), o un texto con
    lo que tiene mal."""
    if not isinstance(m, bytes) or len(m) != 50:
        return f"largo {len(m)}"
    if m[0] != 0x23 or m[9] != 0x21 or m[10:12] != b"\x00\x26":
        return f"envoltura {m[:12].hex()}"
    hora = struct.unpack(">Q", m[1:9])[0]
    (tipo, l26, num, mapa, l20, bot, lt, rt, lx, ly, rx, ry, z1, k85, z2,
     hora2) = struct.unpack("<IHHHHHBBhhhhHHHQ", m[12:])
    if (tipo, l26, num, mapa, l20, z1, k85, z2) != (12, 26, 0, 0x101, 20, 0, 85, 0):
        return f"cabecera {m[12:24].hex()} {m[36:42].hex()}"
    if hora2 != hora:
        return f"horas distintas {hora} {hora2}"
    return (bot, lt, rt, lx, ly, rx, ry, hora)


def leer_evento(m):
    """Una tecla o el raton de la version 3 -> ("tecla", abajo, vk, mods, scan, hora), ("boton", abajo, boton, hora)
    o ("mover", dx, dy, hora); None si no es ninguno (puede ser el estado del control), o un texto con lo que tiene
    mal."""
    if not isinstance(m, bytes) or len(m) < 12 or m[0] != 0x23:
        return None
    hora = struct.unpack(">Q", m[1:9])[0]
    tipo = struct.unpack("<I", m[10:14])[0] if m[9] == 0x22 else struct.unpack("<I", m[12:16])[0]
    if m[9] == 0x21 and tipo == 7:
        if len(m) != 34 or m[10:12] != b"\x00\x16":
            return f"mover: largo {len(m)} {m[:12].hex()}"
        dx, dy, z1, z2, hora2 = struct.unpack(">hhHIQ", m[16:])
        if z1 or z2 or hora2 != hora:
            return f"mover: {m.hex()}"
        return ("mover", dx, dy, hora)
    if m[9] == 0x22 and tipo in (3, 4):
        if len(m) != 28:
            return f"tecla: largo {len(m)}"
        vk, mods, scan, hora2 = struct.unpack(">HHHQ", m[14:])
        if hora2 != hora:
            return f"tecla: horas {hora} {hora2}"
        return ("tecla", int(tipo == 3), vk, mods, scan, hora)
    if m[9] == 0x22 and tipo == 13:
        if len(m) != 16 or m[14:16] not in (b"\x00\x00", b"\x00\x01"):
            return f"haptica: {m.hex()}"
        return ("haptica", m[15], hora)
    if m[9] == 0x22 and tipo in (8, 9):
        if len(m) != 28:
            return f"boton: largo {len(m)}"
        boton, cero, z, hora2 = struct.unpack(">BBIQ", m[14:])
        if cero or z or hora2 != hora:
            return f"boton: {m.hex()}"
        return ("boton", int(tipo == 8), boton, hora)
    return None


# "Ab@1" y Enter: (abajo, codigo virtual, modificadores, scancode), cada una apretada y soltada
TECLAS = [k for vk, mods, scan in [(0x41, 1, 0x1E), (0x42, 0, 0x30), (0x32, 1, 0x03), (0x31, 0, 0x02),
                                   (0x0D, 0, 0x1C)] for k in [(1, vk, mods, scan), (0, vk, mods, scan)]]


def revisar_teclado_raton(eventos, out, err):
    teclas = [(t, e[1:5]) for t, e in eventos if e[0] == "tecla"]
    revisar("teclado: llegan Ab@1 y Enter, cada tecla apretada y soltada, con Shift en la A y la @",
            [k for _, k in teclas] == TECLAS, str([k for _, k in teclas][:12]))
    apretadas = [b - a for (a, ka), (b, kb) in zip(teclas, teclas[1:]) if ka[0] == 1 and kb[0] == 0]
    revisar("teclado: cada tecla queda apretada un momento (unos 40 ms) antes de soltarse",
            len(apretadas) == 5 and min(apretadas) >= 0.025, str([round(x, 3) for x in apretadas]))
    botones = [(i, e[1], e[2]) for i, (_, e) in enumerate(eventos) if e[0] == "boton"]
    revisar("raton: clic izquierdo (apretar y soltar) y luego el derecho",
            [(a, b) for _, a, b in botones] == [(1, 1), (0, 1), (1, 3), (0, 3)], str(botones))
    if len(botones) == 4:
        antes = [e for _, e in eventos[:botones[0][0]] if e[0] == "mover"]
        entre = [e for _, e in eventos[botones[1][0]:botones[2][0]] if e[0] == "mover"]
        revisar("raton: antes del clic izquierdo se movio (5000, -30) en total, en pasos de 4096 o menos",
                (sum(e[1] for e in antes), sum(e[2] for e in antes)) == (5000, -30)
                and all(abs(e[1]) <= 4096 and abs(e[2]) <= 4096 for e in antes) and len(antes) >= 2,
                str([e[1:3] for e in antes]))
        revisar("raton: entre los dos clics se movio (-40, 25)",
                (sum(e[1] for e in entre), sum(e[2] for e in entre)) == (-40, 25), str([e[1:3] for e in entre]))
    ex = lineas(out, "EXTRA")
    num = {k: int(v) for k, v in re.findall(r"(\w+) (-?\d+)", ex[0])} if ex else {}
    revisar("teclado y raton: la app cuenta 5 teclas y 2 clics, sin eventos perdidos",
            num.get("teclas") == 5 and num.get("clics") == 2 and num.get("eventos_perdidos") == 0
            and num.get("movimientos", 0) >= 3, str(ex))
    revisar("teclado y raton: el registro los anota sin decir que se escribio",
            "primera tecla del teclado en pantalla" in err and "clic izquierdo del raton" in err
            and "clic derecho del raton" in err and "primer movimiento del raton" in err and "Ab@1" not in err,
            "")


def revisar_entrada(out, err):
    msgs = VIO["entrada"]
    ts = VIO["t_saludo"]
    latidos = [t for t, m in msgs if m == LATIDO]
    mandos, raros, eventos, horas = [], [], [], []
    for t, m in msgs:
        if m == LATIDO:
            continue
        e = leer_evento(m)
        if e is None:
            d = leer_mando(m)
            (raros.append(d) if isinstance(d, str) else mandos.append((t, d)))
            if not isinstance(d, str):
                horas.append(d[7])
        elif isinstance(e, str):
            raros.append(e)
        else:
            eventos.append((t, e))
            horas.append(e[-1])
    revisar("controles: la app vio el saludo (version 3)",
            re.search(r"saludo de los controles por input_channel_v1 a los \d+ ms: version 3", err) is not None, "")
    revisar("controles: nada antes del saludo", ts and msgs and msgs[0][0] >= ts,
            f"saludo {ts}, primero {msgs[0][0] if msgs else None}")
    revisar("controles: todo es latido, estado v3 de 50 bytes, tecla o raton bien armado", mandos and not raros,
            str(raros[:3]))
    revisar("controles: la hora de todo lo mandado va en aumento", all(b >= a for a, b in zip(horas, horas[1:])), "")
    separaciones = [b - a for a, b in zip(latidos, latidos[1:])]
    revisar("controles: un latido cada 2 s", len(latidos) >= 4 and all(1.8 <= s <= 2.6 for s in separaciones),
            f"{len(latidos)} latidos, separados {[round(s, 2) for s in separaciones]}")
    if len(mandos) > 20:
        t0, t1 = mandos[0][0] + 1, mandos[-1][0] - 1
        en = sum(1 for t, _ in mandos if t0 <= t <= t1)
        revisar("controles: el estado se repite unas 60 veces por segundo (cada 16 ms)",
                t1 > t0 and en / (t1 - t0) >= 45, f"{en / max(t1 - t0, 0.001):.1f} por segundo")
        horas = [d[7] for _, d in mandos]
        llegadas = [t for t, _ in mandos]
        span_hora = (horas[-1] - horas[0]) / 1e6
        span_llegada = llegadas[-1] - llegadas[0]
        revisar("controles: la hora va en aumento y cuadra con el reloj",
                all(b >= a for a, b in zip(horas, horas[1:])) and abs(span_hora - span_llegada) <= 0.1,
                f"hora {span_hora:.3f} s, llegadas {span_llegada:.3f} s")
    estados = [d[:7] for _, d in mandos]
    i1 = estados.index(MANDO_1) if MANDO_1 in estados else -1
    i2 = estados.index(MANDO_2, i1) if i1 >= 0 and MANDO_2 in estados[i1:] else -1
    i3 = estados.index(SUELTO, i2) if i2 >= 0 and SUELTO in estados[i2:] else -1
    revisar("controles: llega la secuencia (A + RT + palanca izq., luego B + Y + arriba + LT + palanca der., luego "
            "suelto)", i1 >= 0 and i2 > i1 and i3 > i2,
            f"{i1} {i2} {i3}; distintos: {sorted(set(estados))[:6]}")
    revisar("controles: nada por el canal parcialmente confiable",
            not [1 for e, _ in VIO["entrada_otros"] if e == "input_channel_partially_reliable"],
            str(VIO["entrada_otros"][:3]))
    hapticas = [(i, e[1]) for i, (_, e) in enumerate(eventos) if e[0] == "haptica"]
    primer_mando = mandos[0][0] if mandos else None
    t_haptica = [t for t, e in eventos if e[0] == "haptica"]
    revisar("vibracion: la app dice una vez, antes del primer estado del control, que el control vibra "
            "(23, hora, 22, 0d 00 00 00 00 01)",
            [v for _, v in hapticas] == [1] and primer_mando is not None and t_haptica[0] <= primer_mando
            and "se le dice al servidor que el control vibra (16 bytes por input_channel_v1)" in err,
            f"{hapticas}, primero {t_haptica[:1]}, primer estado {primer_mando}")
    esperadas = [f"VIBRACION fuerte {v[0]} | debil {v[1]}" for _, v in VIBRACIONES if v]
    revisar("vibracion: las cuatro ordenes (tres formas y la de parar) llegan con sus motores",
            lineas(out, "VIBRACION") == esperadas, f"{lineas(out, 'VIBRACION')} en vez de {esperadas}")
    revisar("vibracion: lo que no es vibracion se anota y no se entrega",
            "<- input_channel_v1 (4 bytes, binario) 24 01 02 03" in err, "")
    revisar_teclado_raton(eventos, out, err)


def goertzel(xs, f):
    w = 2 * math.cos(2 * math.pi * f / 48000)
    a = b = 0.0
    for x in xs:
        a, b = x + w * a - b, a
    return a * a + b * b - w * a * b


def revisar_audio(sd, out):
    ex = lineas(out, "EXTRA")
    num = {k: int(v) for k, v in re.findall(r"(\w+) (-?\d+)", ex[0])} if ex else {}
    revisar("sonido: llegan los paquetes de Opus (50 por segundo), sin perdidos ni errores, y suena",
            num.get("audio", 0) >= 8 * 45 and num.get("perdidos", 1) == 0 and num.get("errores", 1) == 0
            and num.get("tocando") == 1, str(ex))
    ruta = os.path.join(sd, "salida.wav")
    if not os.path.exists(ruta):
        revisar("sonido: la app grabo el WAV", False, ruta)
        return
    with wave.open(ruta, "rb") as w:
        n = w.getnframes()
        datos = w.readframes(n)
    revisar("sonido: el WAV dura lo que se jugo (mas de 7 s)", n >= 7 * 48000, f"{n / 48000:.1f} s")
    if n < 4 * 48000:
        return
    medio = n // 2
    xs = struct.unpack(f"<{2 * 24000}h", datos[medio * 4:(medio + 24000) * 4])
    izq, der = xs[0::2], xs[1::2]
    rms = (sum(x * x for x in izq) / len(izq)) ** 0.5
    i440, i880 = goertzel(izq, 440), goertzel(izq, 880)
    d440, d880 = goertzel(der, 440), goertzel(der, 880)
    revisar("sonido: 440 Hz a la izquierda y 880 Hz a la derecha (estereo bien puesto)",
            rms > 1000 and i440 > 20 * i880 and d880 > 20 * d440,
            f"rms {rms:.0f}, izq 440/880 {i440 / max(i880, 1):.1f}, der 880/440 {d880 / max(d440, 1):.1f}")


def main():
    if not os.path.exists(EXE):
        print("falta prueba_partida.exe: corre antes  bash tools/pc/build.sh")
        return 1
    if not os.path.exists(VIDEO):
        print(f"falta el video ({VIDEO or 'videos/gfn_*.h264'})")
        return 1
    listo = threading.Event()
    threading.Thread(target=hilo_asyncio, args=(listo,), daemon=True).start()
    listo.wait(10)
    srv = ThreadingHTTPServer(("127.0.0.1", 0), Falso2)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{srv.server_address[1]}"
    tmp = tempfile.mkdtemp(prefix="uforce_fase2_")
    sd = os.path.join(tmp, "sd")
    print(f"video: {os.path.basename(VIDEO)}   senalizacion ws://{IP}:{WS_PORT}")
    try:
        print("1. jugar Cyberpunk 2077 (su tienda elegida, Epic) 8 s y salir con - y +")
        rc, out, err, dur = correr(base, sd, {"app": "100029111"}, "Cyberpunk 2077", "jugar", "8")
        comunes(rc, out, err)
        revisar("juega la tienda elegida", "JUGAR Cyberpunk 2077 | EPIC 100029111" in out, str(lineas(out, "JUGAR")))
        revisar("cierra la sesion vieja (estado 2) y no la cerrada (estado 4) antes de crear",
                VIO["deletes"][:1] == ["viejo"] and "cerrada" not in VIO["deletes"], str(VIO["deletes"]))
        revisar("CloudMatch contesto 503 al crear: reintenta a los 2 s", len(VIO["posts"]) == 2
                and 1.8 <= VIO["posts"][1] - VIO["posts"][0] <= 4, str(VIO["posts"]))
        revisar("anuncio contestado una sola vez", len(VIO["puts"]) == 1, str(len(VIO["puts"])))
        ps = pasos(err)
        revisar("pasos: pidiendo, fila, fila, preparando, conectando, oferta, video, cerrando",
                ps == ["Pidiendo un servidor a GeForce NOW...", "En la fila...", "En la fila...",
                       "Preparando el servidor...", "Conectando con el servidor del juego...",
                       "Esperando la oferta de video...", "Conectando el video...", "Cerrando la partida..."], str(ps))
        revisar("la pantalla muestra el lugar en la fila: 5 y luego 3",
                [int(l.split("fila ")[1].split(" ")[0]) for l in lineas(out, "ESTADO PREPARANDO")
                 if "En la fila" in l] == [5, 3], "\n      " + "\n      ".join(lineas(out, "ESTADO PREPARANDO")))
        revisar("al registro: lo sencillo de sessionControlInfo y userIdleWarningTimeoutInMs",
                "partida: sessionControlInfo: maxSessionSec=3600, politica.nombre=FREE" in err
                and "partida: userIdleWarningTimeoutInMs 900000" in err,
                str([l for l in err.splitlines() if "sessionControlInfo" in l or "userIdle" in l]))
        revisar("donde quedo el servidor: NP-FALSA-01, Local",
                any(l.endswith("lugar NP-FALSA-01, Local") for l in lineas(out, "ESTADO JUGANDO")),
                str(lineas(out, "ESTADO JUGANDO")))
        # senalizacion
        revisar("senalizacion: acks de peer_info y de la oferta; pong; latidos",
                {1, 2} <= VIO["acks"] and VIO["pong"] and VIO["hb"] > 0, f"{VIO['acks']} {VIO['pong']} {VIO['hb']}")
        r = VIO["respuesta"] or ""
        v = seccion(r, "video")
        revisar("respuesta: BUNDLE, setup:active, H.264 High restaurado y su RTX",
                "a=group:BUNDLE" in r and "a=setup:active" in r and "profile-level-id=640c1f" in v
                and re.search(r"a=fmtp:\d+ apt=\d+", v) is not None, v[:200])
        revisar(f"respuesta: b=AS:{KBPS} justo despues de m=video, NACK, PLI y transport-cc",
                re.match(rf"m=video [^\r\n]*\r\nb=AS:{KBPS}\r\n", v) is not None and "nack pli" in v
                and URI_TWCC in v and "transport-cc" in v, v[:160])
        a0, a1 = seccion(r, "audio", 0), seccion(r, "audio", 1)
        revisar("respuesta: sonido recvonly (opus) y microfono inactivo",
                "a=recvonly" in a0 and "opus/48000" in a0 and "a=inactive" in a1, f"{a0[:80]!r} {a1[:80]!r}")
        revisar("respuesta: canales de datos (SCTP 5000)", "a=sctp-port:5000" in seccion(r, "application"))
        nv = VIO["nvst"] or ""
        uf = re.search(r"a=ice-ufrag:(\S+)", r)
        hu = re.search(r"a=fingerprint:sha-256 (\S+)", r)
        revisar(f"nvstSdp: ufrag, huella, 1280x720, 60 fps, {KBPS} kbps",
                uf and hu and f"a=general.iceUserNameFragment:{uf.group(1)}\r\n" in nv
                and f"a=general.dtlsFingerprint:sha-256 {hu.group(1)}\r\n" in nv
                and "a=video.clientViewportWd:1280\r\n" in nv and "a=video.maxFPS:60\r\n" in nv
                and f"a=vqos.bw.maximumBitrateKbps:{KBPS}\r\n" in nv, nv[:120])
        cc = VIO["cand_cliente"]
        revisar("candidatos de la app por la senalizacion (sdpMid 0, su ufrag)",
                cc and all(c.get("sdpMid") == "0" and c.get("usernameFragment") == (uf and uf.group(1))
                           and c.get("candidate", "").startswith("candidate:") for c in cc), str(cc[:2]))
        revisar("candidato del servidor antes de la oferta: se guardo y se uso",
                "partida: candidato del servidor" in err, "")
        revisar("no salio de la PC: sin STUN de Google (solo el candidato local)",
                "no resuelvo stun.l.google.com" in err and " typ srflx" not in err, "")
        canales = sorted(VIO["canales"])
        revisar("canales: input_channel_v1 (0, confiable) e input_channel_partially_reliable (2, 300 ms)",
                canales == [("input_channel_partially_reliable", 2, False, 300, None),
                            ("input_channel_v1", 0, True, None, None)], str(canales))
        nuestros = [b for b, mio in VIO["remb"] if mio and b == KBPS * 1000]
        revisar(f"REMB de {KBPS} kbps cada segundo", len(nuestros) >= 6, f"{len(nuestros)} de {len(VIO['remb'])}")
        revisar_twcc()
        # video
        pc_ = lineas(out, "PRIMER CUADRO")
        revisar("el primer cuadro es un IDR", pc_ and pc_[0].endswith("| IDR"), str(pc_))
        cu = lineas(out, "CUADROS")
        es = lineas(out, "ESTAD ")
        n = int(cu[0].split()[1]) if cu else 0
        revisar("unos 60 cuadros por segundo durante 8 s, sin desbordes",
                n >= 8 * 55 and cu[0].endswith("desbordes 0"), str(cu))
        num = {k: int(v) for k, v in re.findall(r"(\w+) (\d+)", es[0])} if es else {}
        revisar(f"se tiraron paquetes ({len(VIO['tirados'])}) y la app los pidio por NACK",
                VIO["tirados"] and num.get("nacks", 0) > 0, str(es))
        revisar("llegaron por RTX y se recuperaron",
                VIO["rtx_salidos"] > 0 and num.get("rtx", 0) > 0 and num.get("recuperados", 0) > 0,
                f"rtx salidos {VIO['rtx_salidos']}, {es}")
        revisar("sin paquetes SRTP malos", num.get("srtpMalos", 1) == 0, str(es))
        revisar("la app conto sus retroalimentaciones transport-cc", num.get("twcc", 0) >= 100, str(es))
        dec, errs, auds = decodificar(os.path.join(sd, "salida.h264"))
        revisar("PyAV decodifica lo que guardo la app (casi todo, casi sin errores)",
                dec >= 0.95 * n and errs <= 2, f"{dec} de {n} cuadros, {errs} errores")
        revisar("sin el AUD del final de cada cuadro (NVIDIA lo pone al final)", auds == 0, str(auds))
        # fase 3
        revisar_audio(sd, out)
        revisar_entrada(out, err)
        revisar("al salir: cierra la senalizacion y borra la sesion (DELETE)",
                VIO["fin_ws"] and VIO["deletes"][-1:] == [SID], f"{VIO['fin_ws']} {VIO['deletes']}")

        print("2. cancelar en la fila (B)")
        rc, out, err, dur = correr(base, sd, {"app": "100013111"}, "fortnite", "cancelar")
        comunes(rc, out, err)
        revisar("ve su lugar en la fila y cancela", "CANCELO (B) en el lugar 5" in out, str(lineas(out, "CANCELO")))
        revisar("borra la sesion y no abre la senalizacion", VIO["deletes"][-1:] == [SID] and VIO["ws"] == 0,
                f"{VIO['deletes']} ws {VIO['ws']}")
        revisar("vuelve a la lista", lineas(out, "ESTADO LISTO")[-1:] == ["ESTADO LISTO | 5 juegos"])

        print("3. el servidor dice BYE a los 3 s de jugar")
        rc, out, err, dur = correr(base, sd, {"app": "100013111", "bye_tras": 3.0}, "fortnite", "fin")
        comunes(rc, out, err)
        fin = lineas(out, "ESTADO FIN")
        revisar("'Terminó la partida' / 'el servidor dijo BYE'",
                fin == ["ESTADO FIN | fortnite | Terminó la partida | el servidor dijo BYE"], str(fin))
        revisar("hubo video antes", lineas(out, "PRIMER CUADRO") and lineas(out, "ESTADO JUGANDO"))
        revisar("borra la sesion y vuelve a la lista (A)", VIO["deletes"][-1:] == [SID]
                and "VUELVO (A)" in out and lineas(out, "ESTADO LISTO")[-1:] == ["ESTADO LISTO | 5 juegos"])

        print("4. el servidor no manda la oferta: peer_info v2 a los 10 s y se rinde a los 30 s")
        rc, out, err, dur = correr(base, sd, {"app": "100013111", "sin_oferta": True}, "fortnite", "fin")
        comunes(rc, out, err)
        v2 = VIO["peer_info_v2"]
        revisar("manda peer_info v2 a los 10 s (Chrome, 1280x720)",
                v2 and 9.5 <= v2[0] <= 12 and v2[1].get("browser") == "Chrome" and v2[1].get("resolution") == "1280x720"
                and v2[1].get("id") == 2, str(v2))
        fin = lineas(out, "ESTADO FIN")
        revisar("'El servidor no mandó la oferta de video' / 'No llegó en 30 s.'",
                fin == ["ESTADO FIN | fortnite | El servidor no mandó la oferta de video | No llegó en 30 s."], str(fin))
        revisar("borra la sesion", VIO["deletes"][-1:] == [SID], str(VIO["deletes"]))

        print("5. avisos del tiempo y, a los 3 s, el video deja de llegar (la senalizacion sigue): espera 8 s y termina")
        rc, out, err, dur = correr(base, sd, {"app": "100013111", "avisos": True, "corte_tras": 3.0,
                                              "corte": "mudo"}, "fortnite", "fin")
        comunes(rc, out, err)
        revisar("hubo anuncios: cuenta gratis, la sesion dura 3600 s", lineas(out, "LIMITE") == ["LIMITE 3600 s"],
                str(lineas(out, "LIMITE")))
        revisar("los dos avisos del tiempo llegan a la pantalla (codigo 1, 300 s; codigo 6, 45 s)",
                lineas(out, "AVISO TIEMPO") == ["AVISO TIEMPO codigo 1 | 300 s", "AVISO TIEMPO codigo 6 | 45 s"],
                str(lineas(out, "AVISO TIEMPO")))
        largos = [l for l in err.splitlines() if "stream: SESSION_LENGTH_TIMER" in l]
        revisar("SESSION_LENGTH_TIMER al registro: el primero con sus campos sencillos, el segundo en corto",
                len(largos) == 2 and all(l.endswith(e) for l, e in zip(largos, SESION_LARGO)), str(largos))
        revisar("lo que falta (beforeEventMS) llega a la pantalla: 3599 s y luego 250 s",
                lineas(out, "FALTA") == ["FALTA 3599 s", "FALTA 250 s"], str(lineas(out, "FALTA")))
        espera = [l for l in err.splitlines() if "partida: 3 s sin video: se espera hasta 8 s a que vuelva por la "
                  "misma conexion" in l]
        revisar("a los 3 s sin video anota que espera (hasta 8 s: la senalizacion sigue abierta)", len(espera) == 1,
                str(espera))
        fin = lineas(out, "ESTADO FIN")
        revisar("'Terminó la partida' / 'Se perdió la conexión: no llegó video en 8 s.'",
                fin == ["ESTADO FIN | fortnite | Terminó la partida | Se perdió la conexión: no llegó video en 8 s."],
                str(fin))
        td = VIO.get("t_borrada")
        revisar("termina y borra la sesion entre 8 y 13 s despues del corte",
                VIO["cortado"] and td and 8 <= td - VIO["cortado"] <= 13 and VIO["deletes"][-1:] == [SID],
                f"{td - VIO['cortado']:.1f} s" if VIO["cortado"] and td else f"{td} {VIO['deletes']}")
        revisar("no reconecta: una sola senalizacion, sin preguntar por la sesion ni RESUME",
                VIO["ws"] == 1 and not VIO["gets_jugando"] and not VIO["resumes"] and "no se reconecta" in err,
                f"{VIO['ws']} {len(VIO['gets_jugando'])} {len(VIO['resumes'])}")
        ps = pasos(err)
        tras = ps[ps.index("Conectando el video...") + 1:] if "Conectando el video..." in ps else ps
        revisar("ningun paso despues de conectar el video (ni 'Reconectando...')", tras == [], str(tras))
        revisar("al terminar se despide (close en la senalizacion)", VIO["cierres"] == [1], str(VIO["cierres"]))

        print("5b. la app corta su red 10 s a los 2 s de video (corte= de ajustes.txt): el video vuelve solo")
        os.environ["UFORCE_CORTE_S"] = "2"
        os.environ["UFORCE_ESPERA_VUELTA_MS"] = "20000"
        try:
            rc, out, err, dur = correr(base, sd, {"app": "100013111"}, "fortnite", "jugar", "20")
        finally:
            del os.environ["UFORCE_CORTE_S"]
            del os.environ["UFORCE_ESPERA_VUELTA_MS"]
        comunes(rc, out, err)
        pr = [l for l in err.splitlines() if "stream: PRUEBA (corte=2 en ajustes.txt): la red se corta 10 s" in l]
        revisar("al registro: el corte de prueba (10 s), una sola vez", len(pr) == 1, str(pr))
        ls = [l for l in err.splitlines() if "se espera hasta 20 s" in l or "volvio solo tras" in l
              or "volvio a contestar el consentimiento" in l]
        # (las lineas de rtc: llevan otro reloj: el orden entre ellas y las de partida: no se compara)
        revisar("a los 3 s sin video espera; el servidor vuelve a contestar y el video vuelve solo",
                len(ls) == 3 and "se espera hasta 20 s" in ls[0]
                and sum("volvio solo tras" in l for l in ls) == 1
                and sum("volvio a contestar" in l for l in ls) == 1, str(ls))
        revisar("sin dar la conexion por perdida: una sola senalizacion, sin preguntar por la sesion",
                VIO["ws"] == 1 and not VIO["gets_jugando"] and "la conexion se perdio" not in err,
                f"{VIO['ws']} {len(VIO['gets_jugando'])}")
        c = lineas(out, "CUADROS")
        revisar("sigue el video hasta que se deja (CUADROS al final)", bool(c), str(c))
        revisar("al dejar se despide y borra la sesion", VIO["cierres"] == [1] and VIO["deletes"][-1:] == [SID],
                f"{VIO['cierres']} {VIO['deletes']}")

        print("5c. la red de la app se corta y NVIDIA la suelta (a los 4 s sin oirla; la consola: 16 s): termina")
        os.environ["UFORCE_CORTE_S"] = "2"
        try:
            rc, out, err, dur = correr(base, sd, {"app": "100013111", "cierra_senal_tras": 4.0}, "fortnite", "fin")
        finally:
            del os.environ["UFORCE_CORTE_S"]
        comunes(rc, out, err)
        fin = lineas(out, "ESTADO FIN")
        revisar("'Terminó la partida' / 'Se perdió la conexión...'",
                len(fin) == 1 and fin[0].startswith("ESTADO FIN | fortnite | Terminó la partida | Se perdió la conexión"),
                str(fin))
        cerrada = [l for l in err.splitlines() if "partida: la senalizacion se cerro" in l]
        revisar("ve que se cerro la senalizacion", len(cerrada) == 1, str(cerrada))
        td = VIO.get("t_borrada")
        sc = VIO["senal_cerrada"]
        revisar("sin la senalizacion espera menos (12 s sin video): borra la sesion antes de 12 s de cerrada",
                sc and td and 0 < td - sc < 12, f"{td - sc:.1f} s" if sc and td else f"{sc} {td}")
        revisar("no reconecta: una sola senalizacion, sin preguntar por la sesion ni RESUME",
                VIO["ws"] == 1 and not VIO["gets_jugando"] and not VIO["resumes"],
                f"{VIO['ws']} {len(VIO['gets_jugando'])} {len(VIO['resumes'])}")
        revisar("borra la sesion", VIO["deletes"][-1:] == [SID], str(VIO["deletes"]))

        print("6. el servidor termina la partida (exitMessage) y cierra: no se reconecta")
        rc, out, err, dur = correr(base, sd, {"app": "100013111", "corte_tras": 3.0, "corte": "fin"},
                                   "fortnite", "fin")
        comunes(rc, out, err)
        fin = lineas(out, "ESTADO FIN")
        revisar("'Terminó la partida' / 'GeForce NOW terminó la sesión.'",
                fin == ["ESTADO FIN | fortnite | Terminó la partida | GeForce NOW terminó la sesión."], str(fin))
        revisar("ni pregunta por la sesion, ni RESUME, ni otra senalizacion",
                not VIO["gets_jugando"] and not VIO["resumes"] and VIO["ws"] == 1,
                f"{len(VIO['gets_jugando'])} {len(VIO['resumes'])} {VIO['ws']}")
        revisar("borra la sesion", VIO["deletes"][-1:] == [SID], str(VIO["deletes"]))

        print("6b. lo mismo cuando ya se cumplio la hora de la cuenta gratis (acortada a 4 s): lo dice")
        os.environ["UFORCE_LIMITE_S"] = "4"
        try:
            rc, out, err, dur = correr(base, sd, {"app": "100013111", "corte_tras": 3.0, "corte": "fin"},
                                       "fortnite", "fin")
        finally:
            del os.environ["UFORCE_LIMITE_S"]
        comunes(rc, out, err)
        fin = lineas(out, "ESTADO FIN")
        revisar("'Terminó la partida' / 'Se acabó la hora de juego de la cuenta gratis.'",
                fin == ["ESTADO FIN | fortnite | Terminó la partida | Se acabó la hora de juego de la cuenta gratis."],
                str(fin))
        cerro = [l for l in err.splitlines() if "partida: GeForce NOW cerro la sesion a los" in l]
        revisar("al registro: a cuantos segundos cerro", len(cerro) == 1, str(cerro))

        print("7. el servidor cierra la conexion sin BYE ni exitMessage: termina sin preguntar ni reconectar")
        rc, out, err, dur = correr(base, sd, {"app": "100013111", "corte_tras": 3.0, "corte": "cierra"},
                                   "fortnite", "fin")
        comunes(rc, out, err)
        fin = lineas(out, "ESTADO FIN")
        revisar("'Terminó la partida' / 'Se perdió la conexión: ...'",
                len(fin) == 1 and fin[0].startswith("ESTADO FIN | fortnite | Terminó la partida | Se perdió la conexión: "),
                str(fin))
        revisar("sin preguntar por la sesion, sin RESUME ni otra senalizacion",
                not VIO["gets_jugando"] and not VIO["resumes"] and VIO["ws"] == 1,
                f"{len(VIO['gets_jugando'])} {len(VIO['resumes'])} {VIO['ws']}")
        revisar("borra la sesion", VIO["deletes"][-1:] == [SID], str(VIO["deletes"]))
    finally:
        srv.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)

    print()
    print(f"RESULTADO: {TOTAL[0]}/{TOTAL[1]}" + ("  TODO BIEN" if TOTAL[0] == TOTAL[1] else "  HAY FALLOS"))
    return 0 if TOTAL[0] == TOTAL[1] else 1


if __name__ == "__main__":
    sys.exit(main())
