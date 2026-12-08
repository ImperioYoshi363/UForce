"""UForce: servidores falsos de GeForce NOW para probar gfn_restest.py sin contactar a NVIDIA (lo usa
probar_local.py).

- CloudMatch falso (HTTP): lista con una sesión vieja, crea la sesión, la tiene en la fila con un anuncio hasta que
  se responda, luego la da por lista con la dirección de la señalización.
- Señalización NVST falsa (WebSocket): peer_info propio y del streamer, acks, latidos, un ping, la oferta en dos
  fragmentos, candidatos; revisa la respuesta (perfil H.264 restaurado, nvstSdp, setup:active).
- Streamer falso (aiortc): oferta al estilo NVIDIA (ice/fingerprint/setup a nivel de sesión, 0.0.0.0, H.264 High en
  el SDP) y manda el H.264 de un archivo tal cual.

  python gfn_falso.py VIDEO.h264 PUERTOS.json
"""
import asyncio, base64, hashlib, json, os, re, socket, struct, sys, threading, time
from fractions import Fraction
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlsplit, parse_qs

import av
from aiortc import RTCConfiguration, RTCPeerConnection, RTCSessionDescription
from aiortc.mediastreams import MediaStreamTrack

VIDEO, PORTS = sys.argv[1], sys.argv[2]
CHECKS = []
STATE = {"polls": 0, "ad_answered": False, "deleted": [], "created": None, "old_listed": False}


def check(name, ok, detail=""):
    CHECKS.append((name, bool(ok)))
    print(f"[falso] {'OK ' if ok else 'MAL'} {name} {detail}", flush=True)


def lan_ip():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect(("192.0.2.1", 9))   # UDP connect no manda nada
    ip = s.getsockname()[0]
    s.close()
    return ip


IP = lan_ip()
WS_PORT = None


# ---------------------------------------------------------------- CloudMatch falso

def session(status, ready=False):
    s = {"sessionId": "abc", "status": status, "seatSetupInfo": {"queuePosition": 0 if ready else 5,
                                                                  "seatSetupEta": 1000, "seatSetupStep": 1}}
    if ready:
        # como la respuesta real (2026-12-08): la resolución en monitorSettings, la zona en customHumanReadableLabels
        s.update({"monitorSettings": [{"monitorId": 0, "widthInPixels": 1280, "heightInPixels": 720,
                                       "framesPerSecond": 60}],
                  "customHumanReadableLabels": {"zone": "NP-FALSA-01", "metroRegion": "Local"}, "gpuType": "falsa",
                  "connectionInfo": [{"usage": 14, "ip": IP, "port": 443,
                                      "resourcePath": f"ws://{IP}:{WS_PORT}/nvst/"}],
                  "iceServerConfiguration": {"iceServers": []}})
    else:
        s.update({"sessionAdsRequired": True, "sessionAds": [{"adId": "ad-1", "adLengthInSeconds": 30}],
                  "connectionInfo": [{"usage": 14, "ip": ".cloudmatchbeta.nvidiagrid.net", "port": 443,
                                      "resourcePath": "/nvst/"}]})
    return {"requestStatus": {"statusCode": 1}, "session": s}


class CM(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def reply(self, code, obj):
        raw = json.dumps(obj).encode()
        self.send_response(code)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(raw)))
        self.end_headers()
        self.wfile.write(raw)

    def body(self):
        n = int(self.headers.get("Content-Length") or 0)
        return json.loads(self.rfile.read(n)) if n else None

    def hdr_ok(self):
        h = self.headers
        return (h.get("nv-client-type") == "BROWSER" and h.get("nv-client-streamer") == "WEBRTC"
                and h.get("Authorization", "").startswith("GFNJWT ") and h.get("x-device-id") == "dev-prueba")

    def do_GET(self):
        path = urlsplit(self.path).path
        if path == "/v2/session":
            first = not STATE["old_listed"]
            STATE["old_listed"] = True
            self.reply(200, {"requestStatus": {"statusCode": 1},
                             "sessions": [{"sessionId": "viejo", "status": 2}] if first else []})
        elif path == "/v2/session/abc":
            STATE["polls"] += 1
            if STATE["ad_answered"] and STATE["polls"] >= 3:
                self.reply(200, session(2, ready=True))
            else:
                self.reply(200, session(1))
        else:
            self.reply(404, {})

    def do_POST(self):
        u = urlsplit(self.path)
        b = self.body()
        if u.path == "/v2/session":
            q = parse_qs(u.query)
            d = (b or {}).get("sessionRequestData") or {}
            mon = (d.get("clientRequestMonitorSettings") or [{}])[0]
            check("crear sesión: encabezados BROWSER/WEBRTC + x-device-id", self.hdr_ok())
            check("crear sesión: appId, 1280x720@60, browser, idioma",
                  d.get("appId") == "123" and mon.get("widthInPixels") == 1280 and mon.get("heightInPixels") == 720
                  and mon.get("framesPerSecond") == 60 and d.get("clientPlatformName") == "browser"
                  and q.get("languageCode") == ["es_MX"], json.dumps(mon))
            check("la sesión vieja se cerró antes de crear", "viejo" in STATE["deleted"])
            STATE["created"] = time.time()
            self.reply(200, session(1))
        else:
            self.reply(404, {})

    def do_PUT(self):
        b = self.body() or {}
        ups = b.get("adUpdates") or [{}]
        ok = b.get("action") == 6 and ups[0].get("adId") == "ad-1" and ups[0].get("adAction") == 5
        check("anuncio respondido (action 6, adAction 5)", ok)
        STATE["ad_answered"] = ok
        STATE["polls"] = 0
        self.reply(200, session(1))

    def do_DELETE(self):
        sid = urlsplit(self.path).path.rsplit("/", 1)[-1]
        STATE["deleted"].append(sid)
        print(f"[falso] DELETE {sid}", flush=True)
        self.reply(200, {"requestStatus": {"statusCode": 1}})


# ---------------------------------------------------------------- WebSocket del lado del servidor

GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"


def frame(op, payload, fin=True):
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


async def read_frame(r):
    b0, b1 = await r.readexactly(2)
    n = b1 & 0x7F
    if n == 126:
        n = struct.unpack(">H", await r.readexactly(2))[0]
    elif n == 127:
        n = struct.unpack(">Q", await r.readexactly(8))[0]
    if not b1 & 0x80:
        raise ValueError("el cliente mandó un cuadro sin máscara")
    mask = await r.readexactly(4)
    data = bytes(x ^ mask[i & 3] for i, x in enumerate(await r.readexactly(n)))
    return b0 & 0x0F, data


# ---------------------------------------------------------------- streamer falso

def read_aus(path, limit=900):
    data = open(path, "rb").read()
    pos = [m.start() for m in re.finditer(b"\x00\x00\x01", data)]
    aus, cur = [], b""
    for k, s in enumerate(pos):
        nal = data[s + 3:(pos[k + 1] if k + 1 < len(pos) else len(data))].rstrip(b"\x00")
        if not nal:
            continue
        cur += b"\x00\x00\x00\x01" + nal
        if nal[0] & 0x1F in (1, 5):
            aus.append(cur)
            cur = b""
            if len(aus) >= limit:
                break
    return aus


class Track(MediaStreamTrack):
    kind = "video"

    def __init__(self, path):
        super().__init__()
        self.aus, self.i, self.t0 = read_aus(path), 0, None

    async def recv(self):
        self.t0 = self.t0 or time.time()
        wait = self.t0 + self.i / 60 - time.time()
        if wait > 0:
            await asyncio.sleep(wait)
        p = av.Packet(self.aus[self.i % len(self.aus)])
        p.pts, p.time_base = self.i * 1500, Fraction(1, 90000)
        self.i += 1
        return p


def nvidia_style(sdp):
    """ice/fingerprint/setup a nivel de sesión, 0.0.0.0, H.264 anunciado como High (640c1f)."""
    lines = sdp.split("\r\n")
    shared = ("a=ice-ufrag:", "a=ice-pwd:", "a=fingerprint:", "a=setup:")
    first_m = next(i for i, l in enumerate(lines) if l.startswith("m="))
    sess = []
    for l in lines:
        if l.startswith(shared) and not any(x.startswith(l.split(":")[0] + ":") for x in sess):
            sess.append(l)
    body, orig = [], {}
    for l in lines[first_m:]:
        if l.startswith(shared):
            continue
        if l.startswith("c=IN IP4 "):
            l = "c=IN IP4 0.0.0.0"
        if l.startswith("a=candidate:"):
            f = l.split(" ")
            f[4] = "0.0.0.0"
            l = " ".join(f)
        m = re.match(r"a=fmtp:(\d+) .*profile-level-id=([0-9a-fA-F]{6})", l)
        if m:
            orig[m.group(1)] = m.group(2)
            l = l.replace(m.group(2), "640c1f")
        body.append(l)
    return "\r\n".join(lines[:first_m] + sess + body), orig


async def ws_session(reader, writer):
    head = (await reader.readuntil(b"\r\n\r\n")).decode()
    req = head.split("\r\n")[0]
    hdrs = {l.split(":", 1)[0].strip().lower(): l.split(":", 1)[1].strip() for l in head.split("\r\n")[1:] if ":" in l}
    q = parse_qs(urlsplit(req.split(" ")[1]).query)
    check("sign_in: v3.0, peer_role 1, pairing_id", q.get("version") == ["3.0"] and q.get("peer_role") == ["1"]
          and q.get("pairing_id") == ["abc"] and urlsplit(req.split(" ")[1]).path == "/nvst/sign_in", req)
    check("Sec-WebSocket-Protocol x-nv-sessionid", hdrs.get("sec-websocket-protocol") == "x-nv-sessionid.abc")
    acc = base64.b64encode(hashlib.sha1((hdrs["sec-websocket-key"] + GUID).encode()).digest()).decode()
    writer.write(("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                  f"Sec-WebSocket-Accept: {acc}\r\nSec-WebSocket-Protocol: x-nv-sessionid.abc\r\n\r\n").encode())
    peer = q["peer_id"][0]

    def send(obj, split=False):
        raw = json.dumps(obj).encode()
        if split:
            writer.write(frame(1, raw[:100], fin=False) + frame(0, raw[100:]))
        else:
            writer.write(frame(1, raw))

    send({"peer_info": {"id": 2, "name": peer, "peer_role": 1, "version": 3, "signalingVersion": "3.0"}})
    send({"ackid": 1, "peer_info": {"id": 1, "name": "OneSdkServer-falso", "peer_role": 0, "version": 3,
                                    "signalingVersion": "3.0"}})
    writer.write(frame(9, b"hola"))

    pc = RTCPeerConnection(RTCConfiguration(iceServers=[]))
    sender = pc.addTrack(Track(VIDEO))
    ctl = pc.createDataChannel("control_channel")
    got = {"acks": set(), "pong": False, "hb": 0, "cands": 0, "answer": None, "chans": [], "remb": []}

    # el REMB del cliente (--remb): el tope que pide, para este video
    from aiortc.rtp import RTCP_PSFB_APP, RtcpPsfbPacket, unpack_remb_fci
    rtcp_in = sender._handle_rtcp_packet

    async def on_rtcp(packet):
        if isinstance(packet, RtcpPsfbPacket) and packet.fmt == RTCP_PSFB_APP:
            bitrate, ssrcs = unpack_remb_fci(packet.fci)
            got["remb"].append((bitrate, sender._ssrc in ssrcs))
        return await rtcp_in(packet)
    sender._handle_rtcp_packet = on_rtcp

    @pc.on("datachannel")
    def on_dc(ch):
        got["chans"].append(ch.label)
        ch.send(b"\x0e\x02\x00\x00\x03\x00")   # "versión de protocolo" inventada

    @pc.on("connectionstatechange")
    def _():
        print(f"[falso] streamer: {pc.connectionState}", flush=True)

    await pc.setLocalDescription(await pc.createOffer())
    offer, orig = nvidia_style(pc.localDescription.sdp)
    send({"ackid": 2, "peer_msg": {"from": 1, "to": 2, "msg": json.dumps({"type": "offer", "sdp": offer})}},
         split=True)
    hb_task = None

    async def beats():
        while True:
            await asyncio.sleep(2)
            send({"hb": 1})
    hb_task = asyncio.ensure_future(beats())
    try:
        while True:
            op, data = await read_frame(reader)
            if op == 8:
                break
            if op == 10:
                got["pong"] = True
                continue
            if op != 1:
                continue
            m = json.loads(data)
            if "ack" in m:
                got["acks"].add(m["ack"])
            if "hb" in m:
                got["hb"] += 1
            pm = m.get("peer_msg")
            if pm:
                if "ackid" in m:
                    send({"ack": m["ackid"]})
                p = json.loads(pm["msg"])
                if p.get("type") == "answer":
                    ans = p["sdp"]
                    check("respuesta de from 2 a 1", pm.get("from") == 2 and pm.get("to") == 1, str(pm.get("from")))
                    check("respuesta con H.264 High restaurado (640c1f)", "profile-level-id=640c1f" in ans)
                    check("respuesta setup:active (cliente DTLS)", "a=setup:active" in ans)
                    check("respuesta con b=AS en video", re.search(r"m=video[^\n]*\r\nb=AS:8000", ans) is not None)
                    nv = p.get("nvstSdp") or ""
                    uf = re.search(r"a=ice-ufrag:(\S+)", ans)
                    check("nvstSdp con ufrag, 1280x720, 60 fps, 8000 kbps",
                          uf and f"a=general.iceUserNameFragment:{uf.group(1)}" in nv
                          and "a=video.clientViewportWd:1280" in nv and "a=video.maxFPS:60" in nv
                          and "a=vqos.bw.maximumBitrateKbps:8000" in nv)
                    for pt, pl in orig.items():   # NVIDIA "acepta" High; el aiortc de aquí necesita su perfil
                        ans = re.sub(rf"(a=fmtp:{pt} .*profile-level-id=)640c1f", rf"\g<1>{pl}", ans)
                    await pc.setRemoteDescription(RTCSessionDescription(ans, "answer"))
                    got["answer"] = True
                elif "candidate" in p:
                    got["cands"] += 1
    except (asyncio.IncompleteReadError, ConnectionError):
        pass
    hb_task.cancel()
    check("acks 1 y 2 recibidos", {1, 2} <= got["acks"], str(got["acks"]))
    check("pong al ping", got["pong"])
    check("latidos del cliente", got["hb"] > 0, str(got["hb"]))
    check("candidatos del cliente por la señalización", got["cands"] > 0, str(got["cands"]))
    check("canales del cliente", "input_channel_v1" in got["chans"], str(got["chans"]))
    # el aiortc de aquí ofrece abs-send-time, así que el del cliente también manda REMB estimados: contar los nuestros
    ours = [b for b, mine in got["remb"] if mine and b == 8_000_000]
    check("REMB del cliente: 8000 kbps para este video", len(ours) >= 3,
          f"{len(ours)} de {len(got['remb'])}: {got['remb'][:6]}")
    await pc.close()
    writer.close()
    print(f"[falso] streamer mandó {pc.getTransceivers()[0].sender.track and 'video'}", flush=True)
    DONE.set()


DONE = None


async def main():
    global WS_PORT, DONE
    DONE = asyncio.Event()
    srv = await asyncio.start_server(ws_session, "0.0.0.0", 0)
    WS_PORT = srv.sockets[0].getsockname()[1]
    http = ThreadingHTTPServer(("127.0.0.1", 0), CM)
    threading.Thread(target=http.serve_forever, daemon=True).start()
    with open(PORTS, "w") as f:
        json.dump({"cloudmatch": f"http://127.0.0.1:{http.server_address[1]}", "ws": WS_PORT, "ip": IP}, f)
    print(f"[falso] CloudMatch http://127.0.0.1:{http.server_address[1]}  NVST ws://{IP}:{WS_PORT}", flush=True)
    try:
        await asyncio.wait_for(DONE.wait(), 240)
    except asyncio.TimeoutError:
        check("terminó a tiempo", False)
    for _ in range(50):
        if "abc" in STATE["deleted"]:
            break
        await asyncio.sleep(0.2)
    check("la sesión se cerró al final", "abc" in STATE["deleted"], str(STATE["deleted"]))
    bad = [n for n, ok in CHECKS if not ok]
    print(f"[falso] RESUMEN: {len(CHECKS) - len(bad)}/{len(CHECKS)} bien" + (f"; fallaron: {bad}" if bad else ""),
          flush=True)


asyncio.run(main())
