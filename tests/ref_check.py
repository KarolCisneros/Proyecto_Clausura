#!/usr/bin/env python3
"""Referencia independiente en Python: compara un CSV de bag_of_words contra el conteo "de libro".
Uso: ref_check.py <carpeta_libros> <csv> <sin_stopwords 0|1> <solo_letras 0|1> <k>"""
import re, sys, csv, glob
from collections import Counter
EN = "i me my myself we our ours ourselves you your yours yourself yourselves he him his himself she her hers herself it its itself they them their theirs themselves what which who whom this that these those am is are was were be been being have has had having do does did doing an the and but if or because as until while of at by for with about against between into through during before after above below to from up down in out on off over under again further then once here there when where why how all any both each few more most other some such no nor not only own same so than too very can will just don should now ll re ve ain aren couldn didn doesn hadn hasn haven isn ma mightn mustn needn shan shouldn wasn weren won wouldn"
ES = "de la que el en los del se las por un para con no una su al lo como más pero sus le ya este sí porque esta entre cuando muy sin sobre también me hasta hay donde quien desde todo nos durante todos uno les ni contra otros ese eso ante ellos esto antes algunos qué unos yo otro otras otra él tanto esa estos mucho quienes nada muchos cual poco ella estar estas algunas algo nosotros mi mis tú te ti tu tus ellas nosotras vosotros vosotras os mío mía míos mías tuyo tuya tuyos tuyas suyo suya suyos suyas nuestro nuestra nuestros nuestras vuestro vuestra vuestros vuestras esos esas es son ser era eran fue fueron ha han había habían está están estaba estaban soy eres somos sido tiene tienen tengo aquí allí ahí así aún cada cómo cuál dónde quién pues sea sean"
STOP = set((EN + " " + ES).split())
LAT = "\u00c0-\u00d6\u00d8-\u00f6\u00f8-\u00ff\u0152\u0153"   # letras latinas acentuadas (sin × ni ÷), Œ œ

def ref(files, nostop, letters):
    cls = "A-Za-z" + ("" if letters else "0-9") + LAT
    pat = re.compile("[" + cls + "]{2,}")
    cs = []
    for f in files:
        t = open(f, "rb").read().decode("utf-8", errors="replace")   # bytes inválidos -> U+FFFD (separador)
        toks = [w.lower() for w in pat.findall(t)]
        if nostop: toks = [w for w in toks if w not in STOP]
        cs.append(Counter(toks))
    vocab = sorted(set().union(*cs)) if cs else []
    return vocab, [[c.get(w, 0) for w in vocab] for c in cs]

def load(p):
    rows = list(csv.reader(open(p, encoding="utf-8")))
    return rows[0], [[int(x) for x in r] for r in rows[1:]]

folder, path, nostop, letters, k = sys.argv[1], sys.argv[2], sys.argv[3] == "1", sys.argv[4] == "1", int(sys.argv[5])
files = sorted(glob.glob(folder + "/*.txt"))[:k]
v, m = ref(files, nostop, letters)
hv, hm = load(path)
print(f"  vs Python: vocab={'OK' if v == hv else 'MAL'} matriz={'OK' if m == hm else 'MAL'} ({len(v)} cols, {len(files)} libros)")
