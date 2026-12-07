#!/usr/bin/env python3
"""Offline editor for a Z-A save ("main" file) -- works on COPIES only.

  za_save.py info  MAIN                    block count, hash check, scalar values
  za_save.py diff  MAIN_A MAIN_B           blocks that differ (find a field: change it in game, save, diff)
  za_save.py get   MAIN KEY                print one block (hex key, e.g. 0x4f35d0dd)
  za_save.py set   MAIN KEY VALUE [-o OUT] set a scalar block (int/float/bool)
  za_save.py patch MAIN KEY OFFSET HEXBYTES [-o OUT]  overwrite bytes inside an object/array block

Writes OUT (default MAIN.edited) and never touches MAIN; refuses to write over an input file.
"""
import sys, struct, os, argparse
import hashlib
INTRO=bytes.fromhex("9EC99CD70ED33C44FB9303DCEB39B42A1947E9634BA2334416BF82A2BA6355B63D9DF24B5F7B6AB2621DC21B68E5C8B53A059000E8A8103DE2ECF00CB2ED4F6D")
OUTRO=bytes.fromhex("D6C01C598BC8B8CB46E153FC828C757513E045DF32693C75F059F8D9A25FB217E08052DBEA8973997579AFCB2E8007E6F126E0030AE66FF641BF7E59C2AE55FD")
PAD=bytes.fromhex("A092D10607DB32A1AE01F5C51E844FE353CA37F4A7B04DA018B7C297DA5F532B75FA4816F8D48A6F6105F4E2FD04B5A30FFC4492CB32E61BB9B12E01B0565336D2D1503DDE5B2E0E52FDDF2F7BCA6350A4675D2317C052E1A6307C2BB670365B2A276933F5637B363F269BA3ED7A5300A448B3509E14A052DE7E102B1B776E00")
M=0xffffffff
def xorpad(b):
    return bytes(x^PAD[i%127] for i,x in enumerate(b))
def file_hash(payload): return hashlib.sha256(INTRO+payload+OUTRO).digest()
class Rng:
    def __init__(s,seed):
        s.st=seed; s.c=0
        for _ in range(bin(seed).count('1')): s.adv()
    def adv(s):
        x=s.st; x^=(x<<2)&M; x^=x>>15; x^=(x<<13)&M; s.st=x
    def next(s):
        b=(s.st>>(8*s.c))&0xff; s.c+=1
        if s.c==4: s.c=0; s.adv()
        return b
SZ={8:1,9:2,10:4,11:8,12:1,13:2,14:4,15:8,16:4,17:8}
def parse(payload):
    blocks=[]; o=0; n=len(payload)
    while o<n:
        key=struct.unpack_from('<I',payload,o)[0]; o+=4
        r=Rng(key); t=payload[o]^r.next(); o+=1
        sub=None
        if t in(1,2): data=b''
        else:
            if t==4:
                ln=sum((payload[o+i]^r.next())<<(8*i) for i in range(4)); o+=4
            elif t==5:
                ln=sum((payload[o+i]^r.next())<<(8*i) for i in range(4)); o+=4
                sub=payload[o]^r.next(); o+=1; ln*=SZ[sub]
            elif t in SZ: ln=SZ[t]
            else: raise ValueError("bad type %d at %d"%(t,o))
            data=bytes(payload[o+i]^r.next() for i in range(ln)); o+=ln
        blocks.append([key,t,sub,bytearray(data)])
    return blocks
def build(blocks):
    out=bytearray()
    for key,t,sub,data in blocks:
        r=Rng(key); out+=struct.pack('<I',key); out.append(t^r.next())
        if t in(4,5):
            ln=len(data) if t==4 else len(data)//SZ[sub]
            out+=bytes(((ln>>(8*i))&0xff)^r.next() for i in range(4))
            if t==5: out.append(sub^r.next())
        out+=bytes(x^r.next() for x in data)
    return bytes(out)
def decrypt_file(raw):
    payload=xorpad(raw[:-32]); return payload, raw[-32:]==file_hash(raw[:-32])
def encrypt_blocks(blocks):
    payload=build(blocks); enc=xorpad(payload); return enc+file_hash(enc)

FMT={8:'B',9:'H',10:'I',11:'Q',12:'b',13:'h',14:'i',15:'q',16:'f',17:'d'}
def load(path):
    raw=open(path,'rb').read()
    p,ok=decrypt_file(raw)
    if not ok: sys.exit("%s: hash does not match: not a Z-A save of this format"%path)
    return parse(p)
def find(bl,key):
    for b in bl:
        if b[0]==key: return b
    sys.exit("no block %#x"%key)
def show(b):
    k,t,s,d=b
    if t in FMT: return "%#x type %d = %s"%(k,t,struct.unpack('<'+FMT[t],bytes(d))[0])
    if t in(1,2): return "%#x bool = %s"%(k,t==1)
    return "%#x type %d sub %s size %d"%(k,t,s,len(d))
def save(bl,out,srcs):
    if any(os.path.abspath(out)==os.path.abspath(x) for x in srcs): sys.exit("refusing to overwrite an input file")
    open(out,'wb').write(encrypt_blocks(bl)); print("wrote",out)
def main():
    a=argparse.ArgumentParser(); a.add_argument('cmd'); a.add_argument('args',nargs='+'); a.add_argument('-o')
    r=a.parse_args(); c=r.cmd; x=r.args
    if c=='info':
        bl=load(x[0]); print(len(bl),"blocks, hash ok")
        for b in bl: print(show(b))
    elif c=='diff':
        A={b[0]:b for b in load(x[0])}; B={b[0]:b for b in load(x[1])}
        for k in sorted(set(A)|set(B)):
            if k not in A or k not in B: print("only in",x[1] if k in B else x[0],"%#x"%k)
            elif A[k][3]!=B[k][3]:
                if len(A[k][3])<=8: print(show(A[k]),"->",show(B[k]))
                else:
                    d=[i for i,(p,q) in enumerate(zip(A[k][3],B[k][3])) if p!=q]
                    print("%#x size %d: %d bytes differ, offsets %d..%d"%(k,len(A[k][3]),len(d),d[0],d[-1]))
    elif c=='get': print(show(find(load(x[0]),int(x[1],0))))
    elif c=='set':
        bl=load(x[0]); b=find(bl,int(x[1],0))
        if b[1] in(1,2): b[1]=1 if x[2].lower() in('1','true') else 2
        elif b[1] in FMT:
            v=float(x[2]) if b[1] in(16,17) else int(x[2],0)
            b[3]=bytearray(struct.pack('<'+FMT[b[1]],v))
        else: sys.exit("not a scalar block")
        save(bl,r.o or x[0]+'.edited',[x[0]])
    elif c=='patch':
        bl=load(x[0]); b=find(bl,int(x[1],0)); off=int(x[2],0); h=bytes.fromhex(x[3])
        if b[1] not in(4,5) or off+len(h)>len(b[3]): sys.exit("bad block or range")
        b[3][off:off+len(h)]=h; save(bl,r.o or x[0]+'.edited',[x[0]])
    else: sys.exit(__doc__)
if __name__=='__main__': main()
