"""Blind predictor. Input: raw pulse timings + temperature labels. No protocol names, no decoder library.
Model: every frame = constant bits + one temperature field (value = +/-T + c, contiguous bits, LSB/MSB first)
+ optional check fields (byte/nibble; sum/xor, offset, inverted) + complement copies. Anything unexplained -> abstain."""
import sys,random,itertools,collections
random.seed(7)
def bits_of(raw,jit):
    d=[max(50,x*(1+random.gauss(0,jit))+random.gauss(0,jit*300)) for x in raw if x>0]
    if len(d)%2: d=d[:-1] if False else d+[99999]
    marks=d[0::2];sp=d[1::2]
    return marks,sp
def two_means(xs):
    xs=sorted(xs);lo,hi=xs[len(xs)//20],xs[-1-len(xs)//20]
    if hi<lo*1.35:return None
    for _ in range(20):
        m=(lo+hi)/2;a=[x for x in xs if x<=m];b=[x for x in xs if x>m]
        if not a or not b:return None
        lo,hi=sum(a)/len(a),sum(b)/len(b)
    return (lo+hi)/2,hi
def frame(raw,jit):
    m,s=bits_of(raw,jit)
    med=sorted(m)[len(m)//2]
    body=[x for x in s if x<sorted(s)[len(s)//2]*6 and x<3000]
    k=two_means(body)
    if k is None:return None
    th,hi=k
    segs=[];cur=[]
    for a,b in zip(m,s):
        if a>med*2.2:            # header mark
            if cur:segs.append(cur)
            cur=[];continue
        if b>hi*1.9:             # gap: the mark before it is a stop mark
            if cur:segs.append(cur)
            cur=[];continue
        cur.append(1 if b>th else 0)
    if cur:segs.append(cur)
    return tuple(tuple(x) for x in segs if x)
def val(b,msb):
    v=0
    for x in (b if msb else reversed(b)): v=v*2+x
    return v
def tobits(v,n,msb):
    b=[(v>>i)&1 for i in range(n)]
    return b[::-1] if msb else b
def solve(train):
    """train: {T: flat bits}. returns list of consistent predictor functions"""
    Ts=sorted(train);n=len(train[Ts[0]]);F=train
    var=[i for i in range(n) if len({F[t][i] for t in Ts})>1]
    if not var:return []
    models=[]
    fields=[]
    for w in (4,5,6,7,8):
        for p in range(0,n-w+1):
            if not any(p<=i<p+w for i in var):continue
            for msb in (0,1):
                vs={t:val(F[t][p:p+w],msb) for t in Ts}
                for sg,mul in ((1,1),(-1,1),(1,2)):
                    c=vs[Ts[0]]-sg*mul*Ts[0]
                    if all(vs[t]==sg*mul*t+c for t in Ts): fields.append((p,w,msb,sg*mul,c))
    for fd in fields:
        p,w,msb,k,c=fd
        rest=[i for i in var if not p<=i<p+w]
        models.append((fd,rest))
    return models
def checks(F,Ts,n,rest,known,fd):
    """find explanations for remaining varying bits; returns list of [(pos,w,fn)] or None"""
    out=[];todo=sorted(rest);opts=[]
    base=0
    while todo:
        i=todo[0];found=[]
        # complement / copy of earlier bits at fixed distance
        for w in (8,4):
            b0=(i//w)*w
            if b0+w>n:continue
            blk=set(range(b0,b0+w))
            for dist in range(-n,n):
                q=b0+dist
                if q<0 or q+w>n or dist==0 or not any(x in known for x in range(q,q+w)) :continue
                if any(x in rest and x not in known for x in range(q,q+w)):continue
                for inv in (0,1):
                    if all(all(F[t][b0+j]==F[t][q+j]^inv for j in range(w)) for t in Ts):
                        found.append((b0,w,('copy',q,inv)))
            for msb in (0,1):
              for unit in (8,4):
                for end in {b0}:
                  for start in range(0,b0,8):
                    for op in ('sum','xor'):
                        for inv in (0,1):
                            M=(1<<w)-1;cs=set()
                            for t in Ts:
                                a=0
                                for q in range(start,end-unit+1,unit):
                                    v=val(F[t][q:q+unit],msb)
                                    a=a+v if op=='sum' else a^v
                                a&=M
                                if inv:a=M-a
                                g=val(F[t][b0:b0+w],msb)
                                cs.add(((g-a)&M) if op=='sum' else g^a)
                            if len(cs)==1: found.append((b0,w,('chk',start,end,unit,msb,op,inv,cs.pop())))
            if found:break
        if not found:return None
        opts.append(found[:400]);b0,w=found[0][0],found[0][1]
        opts[-1]=[f for f in found if f[0]==b0 and f[1]==w]
        known|=set(range(b0,b0+w));todo=[x for x in todo if x not in known]
    return opts
def predict(F,Ts,n,fd,opts,T):
    p,w,msb,k,c=fd;v=k*T+c
    if not 0<=v<(1<<w):return set()
    g=list(F[Ts[0]]);g[p:p+w]=tobits(v,w,msb)
    res=[g]
    for o in opts:
        nxt={}
        for g in res:
            for b0,w2,f in o:
                h=list(g)
                if f[0]=='copy': h[b0:b0+w2]=[x^f[2] for x in g[f[1]:f[1]+w2]]
                else:
                    _,s,e,u,mb,op,inv,cc=f;M=(1<<w2)-1;a=0
                    for q in range(s,e-u+1,u):
                        x=val(g[q:q+u],mb);a=a+x if op=='sum' else a^x
                    a&=M
                    if inv:a=M-a
                    x=(a+cc)&M if op=='sum' else a^cc
                    h[b0:b0+w2]=tobits(x,w2,mb)
                nxt[tuple(h)]=nxt.get(tuple(h),0)+1
        res=[list(x) for x in nxt]
        if len(res)>64:return None
    return {tuple(x) for x in res}
def evaluate(caps,tr):
    F={t:caps[t] for t in tr};Ts=sorted(tr);n=len(F[Ts[0]])
    ms=[]
    for fd,rest in solve(F):
        op=checks(F,Ts,n,rest,set(range(fd[0],fd[0]+fd[1])),fd)
        if op is not None:ms.append((fd,op))
    r={}
    for T in caps:
        if T in tr or not min(tr)<=T<=max(tr) and not EXTRA:continue
        c=set()
        for fd,op in ms:
            q=predict(F,Ts,n,fd,op,T)
            if q is None:c=None;break
            c|=q
        if not c or len(c)>1: r[T]=('abstain',len(c) if c else 0, bool(c) and caps[T] in c)
        else: r[T]=('right' if next(iter(c))==caps[T] else 'WRONG',1,True)
    return r
if __name__=='__main__':
    jit=float(sys.argv[2]);EXTRA=True
    tr=[int(x) for x in sys.argv[3].split(',')]
    raw=collections.defaultdict(dict)
    for l in open(sys.argv[1]):
        a=l.split()
        if len(a)>8: raw[a[0]][int(a[1])]=[int(x) for x in a[2:]]
    tot=collections.Counter();per={}
    for name,d in raw.items():
        caps={}
        for t,x in d.items():
            f=frame(x,jit)
            if f: caps[t]=tuple(b for s in f for b in s),tuple(len(s) for s in f)
        if not all(t in caps for t in tr):per[name]='skip(range/decode)';continue
        sh=caps[tr[0]][1]
        if any(c[1]!=sh for c in caps.values()):per[name]='shape varies';continue
        caps={t:c[0] for t,c in caps.items()}
        if len({caps[t] for t in caps})<len(caps):per[name]='temp not in frame';continue
        r=evaluate(caps,tr);c=collections.Counter(v[0] for v in r.values())
        tot.update(c);per[name]=dict(c)
    for k,v in per.items():print(f'{k:24}{v}')
    print('TOTAL',dict(tot),'protocols',len(per))
    full=sum(1 for v in per.values() if isinstance(v,dict) and set(v)=={'right'})
    print('all held-out right:',full,'| any WRONG:',[k for k,v in per.items() if isinstance(v,dict) and 'WRONG' in v])
