"""Function list (.pdata), string/data xrefs (lis+addi pairs) and call graph for an XEX image.
  python3 analyze.py mp_tu3.img mp_tu3.db
"""
import struct,sys,pickle,capstone
img=open(sys.argv[1],'rb').read(); B=0x82000000
def u32(a): return struct.unpack('>I',img[a-B:a-B+4])[0]
funcs=[]
import pefile
P=pefile.PE(sys.argv[1],fast_load=True); SE={x.Name.rstrip(b'\0').decode():x for x in P.sections}
pd=SE['.pdata']; tx=SE['.text']
for o in range(pd.VirtualAddress,pd.VirtualAddress+pd.Misc_VirtualSize,8):
    beg,fl=struct.unpack('>II',img[o:o+8])
    if beg==0: continue
    funcs.append((beg,((fl>>8)&0x3fffff)*4))
funcs.sort()
md=capstone.Cs(capstone.CS_ARCH_PPC,capstone.CS_MODE_32|capstone.CS_MODE_BIG_ENDIAN); md.detail=False
refs={}   # target -> list of (insn addr)
jumps={}
calls={}  # target -> list of callers
TS,TE=B+tx.VirtualAddress,B+tx.VirtualAddress+tx.Misc_VirtualSize
lis={}
# raw decode fast: do manual decode of lis/addi/ori/lwz/bl via bitfields instead of capstone (speed)
for a in range(TS,TE,4):
    w=u32(a); op=w>>26
    if op==18 and not (w&1):
        li=w&0x03fffffc
        if li&0x02000000: li-=0x04000000
        t=(a+li)&0xffffffff
        jumps.setdefault(t,[]).append(a)
    if op==18 and (w&1):  # bl
        li=w&0x03fffffc
        if li&0x02000000: li-=0x04000000
        t=(a+li)&0xffffffff if not (w&2) else li
        calls.setdefault(t,[]).append(a); continue
    rd=(w>>21)&31; ra=(w>>16)&31; imm=w&0xffff; simm=imm-0x10000 if imm&0x8000 else imm
    if op==15 and ra==0: lis[rd]=(imm<<16)&0xffffffff, a; continue
    if op in (14,32,34,36,38,40,42,44,48,50,52,54,58,62) and ra in lis:  # addi,lwz,lbz,stw,stb,lhz,lha,sth,lfs,lfd,stfs,stfd,ld,std
        hv,la=lis[ra]
        if a-la<0x80:
            t=(hv+simm)&0xffffffff; refs.setdefault(t,[]).append(a)
    if op==24 and ra in lis: pass
    if op==18 or op==19 and ((w>>1)&0x3ff) in (16,528): lis.clear()
pickle.dump(dict(funcs=funcs,refs=refs,calls=calls,jumps=jumps),open(sys.argv[2],'wb'))
print(len(funcs),len(refs),len(calls))
