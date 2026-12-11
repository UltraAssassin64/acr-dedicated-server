"""Resolve the import thunks of an XEX image to names.
  python3 imports.py mp_tu3_hdr.bin mp_tu3.img imports.json <xenia src/xenia/kernel dir>
Names come from Xenia's xam_table.inc / xboxkrnl_table.inc."""
import struct,re,sys,json,os
def table(f):
    T={}
    for m in re.finditer(r'XE_EXPORT\(\s*\w+\s*,\s*(0x[0-9A-Fa-f]+)\s*,\s*(\w+)',open(f).read()): T[int(m.group(1),16)]=m.group(2)
    return T
K=sys.argv[4]
TB={'xam.xex':table(os.path.join(K,'xam','xam_table.inc')),'xboxkrnl.exe':table(os.path.join(K,'xboxkrnl','xboxkrnl_table.inc'))}
H=open(sys.argv[1],'rb').read(); img=open(sys.argv[2],'rb').read()
cnt=struct.unpack('>I',H[20:24])[0]; Hd={}
for i in range(cnt):
    k,v=struct.unpack('>II',H[24+i*8:32+i*8]); Hd[k]=v
o=Hd[0x103FF]; sz,ssz,n=struct.unpack('>III',H[o:o+12])
names=[x.decode() for x in H[o+12:o+12+ssz].split(b'\0') if x]
p=o+12+ssz; out={}
for li in range(n):
    lsz,=struct.unpack('>I',H[p:p+4]); ni,rc=struct.unpack('>HH',H[p+0x24:p+0x28])
    recs=struct.unpack('>%dI'%rc,H[p+0x28:p+0x28+4*rc]); lib=names[ni]
    for r in recs:
        v,=struct.unpack('>I',img[r-0x82000000:r-0x82000000+4]); typ=v>>24; ordn=v&0xffff
        nm=TB.get(lib,{}).get(ordn,'%s_%x'%(lib,ordn))
        out[hex(r)]=(lib,ordn,typ,nm)
    p+=lsz
json.dump(out,open(sys.argv[3],'w'),indent=0)
for k,v in out.items():
    if v[2]==1 and re.search(r'XNet|XOnline|Lsp|XTitleServer|XLive|XUser|XSession|XStorage|XContent|NetDll|XInvite|Dns|XHttp',v[3]): print(k,v)
