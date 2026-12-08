"""Muestra en la PC el log que UForce manda desde la Wii U (el mismo de GreenU).

Las apps usan WHBLogUdp de wut, que manda cada linea por broadcast UDP al puerto 4405.
Uso:  python udp_log.py            (Ctrl+C para salir)
La primera vez Windows puede preguntar si permites a Python en redes privadas: acepta.
"""
import socket
import sys
import time

PUERTO = 4405


def main():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("", PUERTO))
    s.settimeout(0.5)
    print(f"Escuchando el log de la Wii U en UDP {PUERTO}... (Ctrl+C para salir)", flush=True)
    try:
        while True:
            try:
                datos, origen = s.recvfrom(65535)
            except socket.timeout:
                continue
            texto = datos.decode("utf-8", "replace").rstrip("\r\n")
            for linea in texto.splitlines():
                print(f"{time.strftime('%H:%M:%S')} [{origen[0]}] {linea}", flush=True)
    except KeyboardInterrupt:
        pass
    return 0


if __name__ == "__main__":
    sys.exit(main())
