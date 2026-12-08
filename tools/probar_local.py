"""UForce: prueba gfn_restest.py de punta a punta contra servidores falsos (gfn_falso.py), sin contactar a NVIDIA.

  python probar_local.py [VIDEO.h264]

El streamer falso manda el video (por omisión la captura de xCloud de GreenU) y revisa lo que hace el cliente:
CloudMatch (encabezados, cuerpo, sesión vieja, anuncio), la señalización (sign_in, acks, latidos, ping, oferta en
fragmentos, respuesta con el perfil H.264 restaurado y el nvstSdp), ICE/DTLS, canales de datos y el cierre.
Sale con 0 si todo salió bien.
"""
import json, os, subprocess, sys, tempfile, time

AQUI = os.path.dirname(os.path.abspath(__file__))
VIDEO = sys.argv[1] if len(sys.argv) > 1 else \
    os.path.normpath(os.path.join(AQUI, "..", "..", "wup-GreenU", "videos", "xcloud_fortnite.h264"))


def main():
    if not os.path.exists(VIDEO):
        sys.exit(f"no existe el video {VIDEO}")
    with tempfile.TemporaryDirectory(prefix="uforce_") as tmp:
        token = os.path.join(tmp, "token.json")
        with open(token, "w") as f:   # un access token de mentira con sub; no se renueva (vence en el año 2286)
            json.dump({"access_token": "x.eyJzdWIiOiJwcnVlYmEifQ.y", "id_token": None, "expires_at": 9999999999,
                       "device_id": "dev-prueba"}, f)
        puertos = os.path.join(tmp, "puertos.json")
        env = dict(os.environ, PYTHONIOENCODING="utf-8")
        falso = subprocess.Popen([sys.executable, "-u", os.path.join(AQUI, "gfn_falso.py"), VIDEO, puertos],
                                 stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, encoding="utf-8",
                                 env=env)
        for _ in range(100):
            if os.path.exists(puertos) and os.path.getsize(puertos):
                break
            time.sleep(0.1)
        else:
            falso.kill()
            sys.exit("el servidor falso no arrancó:\n" + falso.communicate()[0])
        time.sleep(0.1)
        with open(puertos) as f:
            cfg = json.load(f)
        env.update(GFN_CLOUDMATCH=cfg["cloudmatch"], GFN_TOKEN_FILE=token, GFN_SIN_STUN="1")
        cliente = subprocess.run([sys.executable, "-u", os.path.join(AQUI, "gfn_restest.py"), "test", "--app", "123",
                                  "--segundos", "8", "--remb","--carpeta", os.path.join(tmp, "salida")],
                                 capture_output=True, text=True, encoding="utf-8", env=env, timeout=240)
        try:
            salida_falso = falso.communicate(timeout=60)[0]
        except subprocess.TimeoutExpired:
            falso.kill()
            salida_falso = falso.communicate()[0]
    print("==== CLIENTE (gfn_restest.py) ====")
    print("\n".join(l for l in (cliente.stdout + cliente.stderr).splitlines()
                    if not l.startswith(("[oferta] a=", "[respuesta] a="))))
    print("==== SERVIDORES FALSOS ====")
    print(salida_falso)
    resumen = next((l for l in salida_falso.splitlines() if "RESUMEN:" in l), "")
    bien = resumen.split("RESUMEN:")[1].split()[0] if resumen else "0/1"
    hechos, total = (int(x) for x in bien.split("/"))
    video_ok = "recibido: {'1280x720'" in cliente.stdout
    ok = cliente.returncode == 0 and hechos == total and video_ok
    print(f"==== {'TODO BIEN' if ok else 'FALLÓ'}: cliente sale con {cliente.returncode}, servidores {bien}, "
          f"video {'sí' if video_ok else 'NO'} ====")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
