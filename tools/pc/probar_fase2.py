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

  python -I tools/pc/probar_fase2.py [VIDEO.h264]        (antes: bash tools/pc/build.sh)
"""
import asyncio
import base64
import glob
import hashlib
import json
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
# el streamer ofrece transport-cc en el video, como NVIDIA
aicodecs.HEADER_EXTENSIONS["video"].append(RTCRtpHeaderExtensionParameters(id=5, uri=URI_TWCC))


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
               ssrc_video=None, problemas=[], fin_ws=None, oferta=None)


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
                  "iceServerConfiguration": {"iceServers": []}})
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
                VIO["puts"].append(b)
                a = (b.get("adUpdates") or [{}])[0]
                if b.get("action") != 6 or a.get("adId") != "ad-1" or a.get("adAction") != 5:
                    mal(f"anuncio: {b}")
                return self.responder(200, sesion(1, 1, 5))
            if self.command == "DELETE" and u.path.startswith("/cloudmatch/v2/session/"):
                VIO["deletes"].append(u.path.rsplit("/", 1)[-1])
                VIO.setdefault("t_delete", time.monotonic())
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

    async def latir():
        while True:
            await asyncio.sleep(2)
            mandar({"hb": 1})

    latidos = asyncio.ensure_future(latir())
    tareas = []
    if not CASO.get("sin_oferta"):
        pc = RTCPeerConnection(RTCConfiguration(iceServers=[]))
        pc.addTransceiver("audio", direction="sendonly")  # el sonido del juego (fase 3)
        emisor = pc.addTrack(Pista(leer_aus(VIDEO)))
        pc.createDataChannel("control_channel")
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
    finally:
        srv.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)

    print()
    print(f"RESULTADO: {TOTAL[0]}/{TOTAL[1]}" + ("  TODO BIEN" if TOTAL[0] == TOTAL[1] else "  HAY FALLOS"))
    return 0 if TOTAL[0] == TOTAL[1] else 1


if __name__ == "__main__":
    sys.exit(main())
