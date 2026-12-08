"""Dibuja el icono y las pantallas de arranque de UForce (wiiu/uforce/meta/):

  icon.png        128x128   icono del menu de la Wii U
  splash_tv.png   1280x720  pantalla de arranque en la TV
  splash_drc.png  854x480   pantalla de arranque en el GamePad

Una insignia azul con una "U" blanca y un triangulo de "jugar" dentro, en los colores de la app (main.c). Todo se
dibuja a 4 veces el tamano y se reduce, para que los bordes salgan suaves. El texto usa la fuente que trae Pillow
(Aileron, licencia SIL OFL). Basado en tools/arte/hacer_arte.py de GreenU.

  python -I tools/arte/hacer_arte.py
"""
import os
import sys

from PIL import Image, ImageDraw, ImageFilter, ImageFont

FONDO_ARRIBA = (0x1D, 0x24, 0x31)
FONDO_ABAJO = (0x0A, 0x0D, 0x13)
AZUL_CLARO = (0x7F, 0xC1, 0xFF)
AZUL = (0x4D, 0xA3, 0xFF)
AZUL_OSCURO = (0x22, 0x66, 0xD0)
BLANCO = (0xF2, 0xF5, 0xF7)

S = 4  # sobremuestreo

AQUI = os.path.dirname(os.path.abspath(__file__))
SALIDA = os.path.join(AQUI, "..", "..", "wiiu", "uforce", "meta")


def degradado(w, h, arriba, abajo):
    """Vertical, de 'arriba' a 'abajo'."""
    col = Image.new("RGB", (1, h))
    for y in range(h):
        t = y / max(1, h - 1)
        col.putpixel((0, y), tuple(round(a + (b - a) * t) for a, b in zip(arriba, abajo)))
    return col.resize((w, h))


def mascara_u(w, h, cx, cy, lado):
    """La "U": dos palos y media vuelta abajo, de trazo grueso con las puntas redondas. 'lado' = la caja."""
    m = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(m)
    grosor = lado * 0.17
    ancho = lado * 0.62               # de centro a centro de los palos
    arriba = cy - lado * 0.36
    radio = ancho / 2
    centro_curva = cy + lado * 0.36 - radio - grosor / 2
    xi, xd = cx - radio, cx + radio
    g = grosor / 2
    # lo de afuera (rectangulo + media vuelta) y luego el hueco de adentro, con las mismas medidas: sin escalones
    d.rectangle([xi - g, arriba, xd + g, centro_curva], fill=255)
    d.pieslice([xi - g, centro_curva - radio - g, xd + g, centro_curva + radio + g], 0, 180, fill=255)
    d.rectangle([xi + g, arriba - grosor, xd - g, centro_curva], fill=0)
    d.pieslice([xi + g, centro_curva - radio + g, xd - g, centro_curva + radio - g], 0, 180, fill=0)
    for x in (xi, xd):
        r = grosor / 2
        d.ellipse([x - r, arriba - r, x + r, arriba + r], fill=255)
    return m


def triangulo(d, cx, cy, alto, color):
    """Triangulo de 'jugar' con las puntas redondeadas, centrado a la vista en (cx, cy)."""
    ancho = alto * 0.88
    # el centro de masa de un triangulo esta a 1/3 de la base: se corre a la derecha para que se vea centrado
    x0 = cx - ancho * 0.42
    pts = [(x0, cy - alto / 2), (x0, cy + alto / 2), (x0 + ancho, cy)]
    r = alto * 0.09
    d.polygon(pts, fill=color)
    d.line(pts + [pts[0]], fill=color, width=int(r * 2), joint="curve")
    for x, y in pts:
        d.ellipse([x - r, y - r, x + r, y + r], fill=color)


def logo(lienzo, cx, cy, lado):
    """Insignia cuadrada redondeada con degradado azul, sombra suave, la "U" y el triangulo."""
    w, h = lienzo.size
    m = Image.new("L", (w, h), 0)
    ImageDraw.Draw(m).rounded_rectangle([cx - lado / 2, cy - lado / 2, cx + lado / 2, cy + lado / 2],
                                        radius=lado * 0.24, fill=255)
    # sombra
    sombra = m.filter(ImageFilter.GaussianBlur(lado * 0.04))
    lienzo.paste(Image.new("RGB", (w, h), (0, 0, 0)), (0, int(lado * 0.035)), sombra.point(lambda v: v * 0.55))
    # insignia con degradado de arriba (claro) a abajo (oscuro)
    azul = Image.new("RGB", (w, h), AZUL_CLARO)
    arriba = int(cy - lado / 2)
    azul.paste(degradado(w, int(lado) + 1, AZUL_CLARO, AZUL_OSCURO), (0, max(0, arriba)))
    lienzo.paste(azul, (0, 0), m)
    # la U y, dentro, el triangulo
    lienzo.paste(Image.new("RGB", (w, h), BLANCO), (0, 0), mascara_u(w, h, cx, cy, lado * 0.78))
    triangulo(ImageDraw.Draw(lienzo), cx, cy - lado * 0.02, lado * 0.22, BLANCO)


def icono():
    n = 128 * S
    im = degradado(n, n, FONDO_ARRIBA, FONDO_ABAJO)
    logo(im, n / 2, n * 0.49, n * 0.80)
    return im.resize((128, 128), Image.LANCZOS)


def splash(w, h):
    W, H = w * S, h * S
    im = degradado(W, H, FONDO_ARRIBA, FONDO_ABAJO)
    logo(im, W / 2, H * 0.37, H * 0.36)
    d = ImageDraw.Draw(im)
    tam = int(H * 0.13)
    f = ImageFont.load_default(size=tam)
    texto = "UForce"
    grosor = int(tam * 0.022)  # Aileron solo viene en normal: un borde del mismo color la hace negrita
    aire = tam * 0.045         # y un poco de aire entre letras para que no se peguen
    anchos = [d.textlength(c, font=f) + 2 * grosor for c in texto]
    total = sum(anchos) + aire * (len(texto) - 1)
    tx, ty = (W - total) / 2, H * 0.66
    for c, a in zip(texto, anchos):
        d.text((tx + grosor, ty), c, font=f, fill=BLANCO, stroke_width=grosor, stroke_fill=BLANCO)
        tx += a + aire
    # rayita azul debajo
    lw = W * 0.08
    d.rounded_rectangle([W / 2 - lw / 2, H * 0.86, W / 2 + lw / 2, H * 0.86 + H * 0.012], radius=H * 0.006,
                        fill=AZUL)
    return im.resize((w, h), Image.LANCZOS)


def main():
    os.makedirs(SALIDA, exist_ok=True)
    icono().save(os.path.join(SALIDA, "icon.png"))
    splash(1280, 720).save(os.path.join(SALIDA, "splash_tv.png"))
    splash(854, 480).save(os.path.join(SALIDA, "splash_drc.png"))
    print("listo:", os.path.normpath(SALIDA))


if __name__ == "__main__":
    sys.exit(main())
