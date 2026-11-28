import re, sys, csv, glob
STOP=set("i me my myself we our ours ourselves you your yours yourself yourselves he him his himself she her hers herself it its itself they them their theirs themselves what which who whom this that these those am is are was were be been being have has had having do does did doing an the and but if or because as until while of at by for with about against between into through during before after above below to from up down in out on off over under again further then once here there when where why how all any both each few more most other some such no nor not only own same so than too very can will just don should now ll re ve ain aren couldn didn doesn hadn hasn haven isn ma mightn mustn needn shan shouldn wasn weren won wouldn".split())
from collections import Counter
def ref(files, nostop, letters):
    pat = r'[A-Za-z]{2,}' if letters else r'[A-Za-z0-9]{2,}'
    cs=[]
    for f in files:
        t=open(f,'rb').read().decode('latin-1')
        toks=[w.lower() for w in re.findall(pat,t)]
        if nostop: toks=[w for w in toks if w not in STOP]
        cs.append(Counter(toks))
    vocab=sorted(set().union(*cs))
    return vocab,[[c.get(w,0) for w in vocab] for c in cs]
def load(p):
    rows=list(csv.reader(open(p)))
    return rows[0],[[int(x) for x in r] for r in rows[1:]]
folder,path,nostop,letters,k=sys.argv[1],sys.argv[2],sys.argv[3]=='1',sys.argv[4]=='1',int(sys.argv[5])
files=sorted(glob.glob(folder+'/*.txt'))[:k]
v,m=ref(files,nostop,letters); hv,hm=load(path)
print(f"  vs Python: vocab={'OK' if v==hv else 'MAL'} matriz={'OK' if m==hm else 'MAL'} ({len(v)} cols, {len(files)} libros)")
