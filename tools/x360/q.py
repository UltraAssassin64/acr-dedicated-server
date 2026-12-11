"""Interactive query helpers over an analysed image.  Set ACR_WORK to the folder holding
mp_tu3.img, mp_tu3.db (from analyze.py) and imports.json (from imports.py), then:
    python3 -c "from q import *; print(dis(0x8340cea0))"
"""
import pickle,bisect,struct,re,sys,json,os
B=0x82000000
W=os.environ.get('ACR_WORK','.')
img=open(os.path.join(W,'mp_tu3.img'),'rb').read(); D=pickle.load(open(os.path.join(W,'mp_tu3.db'),'rb'))
F=D['funcs']; FB=[f[0] for f in F]
IMP={int(k,16):v[3] for k,v in json.load(open(os.path.join(W,'imports.json'))).items() if v[2]==1}
def func(a):
    i=bisect.bisect_right(FB,a)-1
    return F[i] if i>=0 and a<F[i][0]+F[i][1] else None
def cstr(a):
    o=a-B; e=img.index(b'\0',o); return img[o:e].decode('latin1')
def find(s):
    return [m.start()+B for m in re.finditer(re.escape(s.encode()),img)]
def strrefs(s,exact=False):
    out=[]
    for a in find(s):
        # back up to string start
        o=a-B
        while o>0 and 32<=img[o-1]<127: o-=1
        st=o+B
        for r in D['refs'].get(st,[]): out.append((st,r,func(r)))
    return out
def callees(f):
    return sorted({t for t,cs in D['calls'].items() for c in cs if f[0]<=c<f[0]+f[1]})
def strs_in(f):
    out=[]
    for t,rs in D['refs'].items():
        for r in rs:
            if f[0]<=r<f[0]+f[1]:
                try:
                    s=cstr(t)
                    if len(s)>=3 and all(32<=ord(c)<127 for c in s): out.append((r,s))
                except: pass
    return sorted(out)
def name(a): return IMP.get(a,'sub_%08x'%a)
import capstone
MD=capstone.Cs(capstone.CS_ARCH_PPC,capstone.CS_MODE_32|capstone.CS_MODE_BIG_ENDIAN)
RS={r:t for t,rs in D['refs'].items() for r in rs}
def dis(a,n=None):
    f=func(a) if n is None else (a,n*4)
    o=f[0]-B; code=img[o:o+f[1]]
    out=[]
    a0=f[0]
    for i in range(0,len(code),4):
        ins=list(MD.disasm(code[i:i+4],a0+i))
        s=('%s %s'%(ins[0].mnemonic,ins[0].op_str)) if ins else '.long 0x%s'%code[i:i+4].hex()
        a=a0+i
        if a in RS:
            t=RS[a]
            try:
                cs=cstr(t)
                if cs and all(32<=ord(c)<127 for c in cs[:40]): s+='   ; "%s"'%cs[:70]
                else: s+='   ; ->%08x'%t
            except: s+='   ; ->%08x'%t
        w=struct.unpack('>I',code[i:i+4])[0]
        if w>>26==18 and w&1:
            t=int(s.split()[1],16) if s.split()[1].startswith('0x') else 0
            s+='   ; '+name(t)
        out.append('%08x  %s'%(a,s))
    return '\n'.join(out)
def tree(a,depth=2,seen=None,ind=0):
    seen=seen or set(); f=func(a)
    if not f or f[0] in seen: return
    seen.add(f[0])
    ss=[s for _,s in strs_in(f)]
    print('  '*ind+'%s [%d] %s'%(name(f[0]),f[1]//4,'; '.join(x[:50] for x in ss[:6])))
    for c in callees(f):
        if c in IMP: print('  '*(ind+1)+'** '+IMP[c])
        elif depth>0: tree(c,depth-1,seen,ind+1)
def xcallers(t):
    r=[]
    for c in D['calls'].get(t,[])+D['jumps'].get(t,[]):
        f=func(c); ft=func(t)
        if f and (not ft or f[0]!=ft[0]): r.append((c,f))
    return r
