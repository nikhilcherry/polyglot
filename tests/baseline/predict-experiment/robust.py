import sys,random,collections,importlib.util
sp=importlib.util.spec_from_file_location('solve',sys.argv[1]);S=importlib.util.module_from_spec(sp);sp.loader.exec_module(S);S.EXTRA=True
raw=collections.defaultdict(dict)
for l in open(sys.argv[2]):
    a=l.split()
    if len(a)>8: raw[a[0]][int(a[1])]=[int(x) for x in a[2:]]
def run(label,tr,jit=.04,bias=0,inside=False,shuffle=False,seed=1):
    S.random.seed(seed);rr=random.Random(seed);tot=collections.Counter();full=any_=0;wr=[];used=0
    for name,d in raw.items():
        caps={}
        for t,x in d.items():
            y=[(v+bias if i%2==0 else max(60,v-bias)) if v else 0 for i,v in enumerate(x)]
            try:f=S.frame(y,jit)
            except Exception:f=None
            if f:caps[t]=(tuple(b for s in f for b in s),tuple(len(s) for s in f))
        if not all(t in caps for t in tr) or len({c[1] for c in caps.values()})>1:continue
        c={t:v[0] for t,v in caps.items()}
        if len(set(c.values()))<len(c):continue
        used+=1
        if shuffle:
            fr=[c[t] for t in tr]
            while True:
                p=fr[:];rr.shuffle(p)
                if p!=fr and p!=fr[::-1]:break
            truth=dict(c)
            for t,v in zip(tr,p):c[t]=v
        r=S.evaluate(c,tr)
        if inside:r={t:v for t,v in r.items() if min(tr)<t<max(tr)}
        k=collections.Counter(v[0] for v in r.values());tot.update(k)
        if r and set(k)=={'right'}:full+=1
        wr+=[(name,t) for t,v in r.items() if v[0]=='WRONG']
    print(f"{label:44} usable={used} all-right={full} right={tot['right']} wrong={tot['WRONG']} abstain={tot['abstain']} {wr[:6]}",flush=True)
A=[18,19,21,24,28]
run('5 taught, all others',A)
run('5 taught, only inside 18-28',A,inside=True)
run('4 taught 18,20,23,28 inside',[18,20,23,28],inside=True)
run('3 taught 18,21,28 inside',[18,21,28],inside=True)
run('5 taught inside, receiver bias +80us',A,bias=80,inside=True)
run('5 taught inside, jitter 8%',A,jit=.08,inside=True)
run('5 taught inside, jitter 12%',A,jit=.12,inside=True)
for s in (1,2,3):run(f'CONTROL: wrong labels seed {s}',A,inside=True,shuffle=True,seed=s)
