"""PDB reader: public symbols (rva -> names) and class layouts. Library for verify.py, and a command line:
  python -E -P tools/gamepdb.py game.pdb Actor Mob MinecraftCamera::CameraOrbitComponent   (class layouts)
  python -E -P tools/gamepdb.py game.pdb ?bobHurt                                          (symbols containing the text)"""
import struct,sys
f=open(sys.argv[1],'rb');h=f.read(56);bs,_,_,ds,_,dm=struct.unpack('<6I',h[32:56])
def blk(i):f.seek(i*bs);return f.read(bs)
nd=(ds+bs-1)//bs;mp=b''.join(blk(dm+i) for i in range((nd*4+bs-1)//bs))
d=b''.join(blk(x) for x in struct.unpack('<%dI'%nd,mp[:nd*4]))[:ds]
n=struct.unpack('<I',d[:4])[0];sz=struct.unpack('<%dI'%n,d[4:4+4*n]);o=4+4*n;st=[]
for s in sz:
    s=0 if s==0xffffffff else s;c=(s+bs-1)//bs;st.append((s,struct.unpack('<%dI'%c,d[o:o+4*c])));o+=4*c
def stream(i):return b''.join(blk(x) for x in st[i][1])[:st[i][0]]
guid=stream(1)[12:28]
def publics():
    """rva -> [names]; code is PDB segment 1, which starts at RVA 0x1000"""
    sy=stream(struct.unpack_from('<H',stream(3),20)[0]);p=0;out={}
    while p+4<=len(sy):
        l,k=struct.unpack_from('<HH',sy,p)
        if k==0x110e:
            off,seg=struct.unpack_from('<IH',sy,p+8)
            if seg==1:out.setdefault(off+0x1000,[]).append(sy[p+14:p+2+l].split(b'\0')[0].decode('latin1'))
        p+=l+2
    return out
t=stream(2)
_,hs,lo,hi,_=struct.unpack('<5I',t[:20]);p=hs;off=[]
for i in range(lo,hi):
    off.append(p);p+=2+struct.unpack_from('<H',t,p)[0]
def num(p):
    v=struct.unpack_from('<H',t,p)[0]
    if v<0x8000:return v,p+2
    k={0x8000:('b',1),0x8001:('h',2),0x8002:('H',2),0x8003:('i',4),0x8004:('I',4),0x8009:('q',8),0x800a:('Q',8)}[v]
    return struct.unpack_from('<'+k[0],t,p+2)[0],p+2+k[1]
def st_(p):e=t.index(b'\0',p);return t[p:e].decode('latin1'),e+1
B={0x03:'void',0x10:'char',0x20:'uchar',0x70:'char',0x11:'short',0x21:'ushort',0x72:'short',0x73:'ushort',0x74:'int',0x75:'uint',0x12:'long',0x22:'ulong',0x13:'i64',0x23:'u64',0x76:'i64',0x77:'u64',0x40:'float',0x41:'double',0x30:'bool',0x68:'i8',0x69:'u8',0x71:'wchar'}
def type_name(i,dep=0):
    if i<lo:return B.get(i&0xff,hex(i))+('*' if i&0x700 else '')
    p=off[i-lo];k=struct.unpack_from('<H',t,p+2)[0];q=p+4
    if k in(0x1504,0x1505):
        _,_,_,_,_=struct.unpack_from('<HHIII',t,q);s,q=num(q+16);return st_(q)[0]
    if k==0x1506:
        s,q=num(q+8);return st_(q)[0]
    if k==0x1507:return st_(q+12)[0]
    if dep>4:return'?'
    if k==0x1002:return type_name(struct.unpack_from('<I',t,q)[0],dep+1)+'*'
    if k==0x1001:return type_name(struct.unpack_from('<I',t,q)[0],dep+1)
    if k==0x1503:
        e,_=struct.unpack_from('<II',t,q);s,_=num(q+8);return type_name(e,dep+1)+'[bytes %#x]'%s
    if k==0x1205:
        e,l,b=struct.unpack_from('<IBB',t,q);return type_name(e,dep+1)+' :%d@%d'%(l,b)
    return'kind%x'%k
def fields(i):
    p=off[i-lo];e=p+2+struct.unpack_from('<H',t,p)[0];p+=4
    while p<e:
        if t[p]>=0xf0:p+=t[p]&15;continue
        k=struct.unpack_from('<H',t,p)[0]
        if k==0x150d:
            ty=struct.unpack_from('<I',t,p+4)[0];o,q=num(p+8);nm,p=st_(q);yield o,type_name(ty),nm
        elif k==0x1400:
            ty=struct.unpack_from('<I',t,p+4)[0];o,p=num(p+8);yield o,'BASE',type_name(ty)
        elif k in(0x1401,0x1402):
            _,p=num(p+12);_,p=num(p)
        elif k==0x1404:yield from fields(struct.unpack_from('<I',t,p+4)[0]);p+=8
        elif k==0x1409:p+=8
        elif k==0x150e:_,p=st_(p+8)
        elif k==0x1510:_,p=st_(p+8)
        elif k==0x150f:_,p=st_(p+8)
        elif k==0x1511:
            a=struct.unpack_from('<H',t,p+2)[0];p+=8
            if (a>>2)&7 in(4,6):p+=4
            _,p=st_(p)
        elif k==0x1502:v,q=num(p+4);nm,p=st_(q);yield v,'enum',nm
        else:yield -1,'UNKNOWN',hex(k);return
def layouts(want):
    """name -> (size, [(offset, type, field)]) for the classes in `want`"""
    want=set(want);out={}
    for i in range(lo,hi):
        p=off[i-lo];k=struct.unpack_from('<H',t,p+2)[0]
        if k in(0x1504,0x1505,0x1507):
            q=p+4
            if k==0x1507:c,pr,_,fl=struct.unpack_from('<HHII',t,q);nm=st_(q+12)[0];s=0
            else:c,pr,fl,_,_=struct.unpack_from('<HHIII',t,q);s,r=num(q+16);nm=st_(r)[0]
            if not pr&0x80 and nm in want and nm not in out:out[nm]=(s,list(fields(fl)))
    return out
if __name__=='__main__':
    names=sys.argv[2:]
    for text in (x[1:] for x in names if x[0]=='?'):
        for rva,ns in sorted(publics().items()):
            for x in ns:
                if text in x:print('%x %s'%(rva,x[:200]))
    for nm,(s,fs) in layouts(x for x in names if x[0]!='?').items():
        print('==',nm,'size',hex(s))
        for a in fs:print('  +%-6s %s  %s'%(hex(a[0]),a[2],a[1][:110]))
