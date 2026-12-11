"""Revisa las traducciones de UForce: cada texto en espanol que la app traduce (lo que va dentro de T(), de
gfn_i_paso, gfn_i_fin, poner_paso y poner_error, con los dos lados de un "a ? b : c") debe estar en la tabla
TEXTOS de wiiu/uforce/source/idioma.c con sus tres traducciones (ingles, portugues de Brasil y frances), y cada
traduccion debe llevar los mismos %d/%s/%u... en el mismo orden. Tambien lista las filas de la tabla cuyo texto
ya no aparece en ningun lado del codigo. No toca nada.

  python -I tools/pc/revisar_idiomas.py
"""
import glob
import os
import re
import sys

RAIZ = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
FUENTES = os.path.join(RAIZ, "wiiu", "uforce", "source")
TRADUCEN = ("T", "gfn_i_paso", "gfn_i_fin", "poner_paso", "poner_error")
NO_SON_DE_LA_APP = ("idioma.c", "qrcodegen.c")

CADENA = r'"(?:[^"\\]|\\.)*"'
VARIAS = rf'{CADENA}(?:\s*{CADENA})*'
CARACTER = r"'(?:[^'\\]|\\.)+'"
FORMATO = re.compile(r'%[-+ #0]*\d*(?:\.\d+)?(?:ll|l|h|z)?[diouxXfFeEgGcsp%]')


def unir(literal):
    """Cadenas de C pegadas -> un texto (con los escapes basicos resueltos)."""
    t = "".join(p[1:-1] for p in re.findall(CADENA, literal))
    return t.replace('\\"', '"').replace("\\n", "\n").replace("\\\\", "\\")


def sin_comentarios(c):
    """Quita los comentarios sin tocar lo que hay dentro de las cadenas."""
    salida, i = [], 0
    while i < len(c):
        if c[i] in "\"'":
            m = re.match(CADENA if c[i] == '"' else CARACTER, c[i:])
            salida.append(m.group(0))
            i += len(m.group(0))
        elif c.startswith("//", i):
            j = c.find("\n", i)
            i = len(c) if j < 0 else j
        elif c.startswith("/*", i):
            j = c.find("*/", i + 2)
            salida.append("\n" * c.count("\n", i, j))
            i = len(c) if j < 0 else j + 2
        else:
            salida.append(c[i])
            i += 1
    return "".join(salida)


def argumentos(c, i):
    """El texto entre el parentesis que abre en c[i] y el que lo cierra (saltando las cadenas)."""
    nivel, j = 0, i
    while j < len(c):
        if c[j] in "\"'":
            j += len(re.match(CADENA if c[j] == '"' else CARACTER, c[j:]).group(0))
            continue
        if c[j] == "(":
            nivel += 1
        elif c[j] == ")":
            nivel -= 1
            if nivel == 0:
                return c[i + 1:j]
        j += 1
    return ""


def tabla():
    with open(os.path.join(FUENTES, "idioma.c"), encoding="utf-8") as f:
        c = sin_comentarios(f.read())
    c = c[c.index("TEXTOS[]"):]
    filas = {}
    for m in re.finditer(rf'\{{\s*({VARIAS})\s*,\s*\{{\s*({VARIAS})\s*,\s*({VARIAS})\s*,\s*({VARIAS})\s*\}}\s*\}}', c):
        filas.setdefault(unir(m.group(1)), []).append([unir(m.group(k)) for k in (2, 3, 4)])
    return filas


def fuentes():
    for ruta in sorted(glob.glob(os.path.join(FUENTES, "*.c"))):
        if os.path.basename(ruta) not in NO_SON_DE_LA_APP:
            with open(ruta, encoding="utf-8") as f:
                yield os.path.basename(ruta), sin_comentarios(f.read())


def main():
    sys.stdout.reconfigure(encoding="utf-8")
    filas = tabla()
    traducidos, literales = {}, set()
    llamada = re.compile(r'\b(' + "|".join(TRADUCEN) + r')\s*\(')
    for nombre, c in fuentes():
        for m in re.finditer(VARIAS, c):
            literales.add(unir(m.group(0)))
        for m in llamada.finditer(c):
            args = argumentos(c, m.end() - 1)
            linea = c.count("\n", 0, m.start()) + 1
            for lit in re.finditer(VARIAS, args):
                t = unir(lit.group(0))
                if t.strip() and t != "%s":
                    traducidos.setdefault(t, f"{nombre}:{linea}")
    malos = 0
    for es, donde in sorted(traducidos.items(), key=lambda x: x[1]):
        if es not in filas:
            print(f"FALTA  {donde}: {es!r}")
            malos += 1
    for es, trads in filas.items():
        if len(trads) > 1:
            print(f"REPETIDA  {es!r} ({len(trads)} filas)")
            malos += 1
        formato = FORMATO.findall(es)
        for t in trads[0]:
            if not t.strip():
                print(f"VACIA  {es!r}")
                malos += 1
            elif FORMATO.findall(t) != formato:
                print(f"FORMATO  {es!r} -> {t!r}: {FORMATO.findall(t)} en vez de {formato}")
                malos += 1
    sobran = [es for es in filas if es not in literales]
    for es in sobran:
        print(f"(ya no esta en el codigo)  {es!r}")
    print(f"{len(traducidos)} textos traducidos en el codigo, {len(filas)} filas en la tabla, {malos} problemas, "
          f"{len(sobran)} filas sin uso")
    return 1 if malos else 0


if __name__ == "__main__":
    sys.exit(main())
