#!/usr/bin/env python3
"""odd.py NEW_DIR : a folder of files that a stranger may have: right, strange and broken ones. Nothing is taken from outside, the same bytes every time."""
import sys,os,io,tarfile,gzip,zlib,random,struct
d=sys.argv[1].encode(); os.mkdir(d); R=random.Random(6)
words=[bytes(R.choices(b'abcdefghijklmnop',k=R.randint(2,9))) for _ in range(900)]
def text(n,seed): r=random.Random(seed); return b''.join(b' '.join(r.choices(words,k=9))+b'\n' for _ in range(n))
def put(name,b):
    p=os.path.join(d,name if isinstance(name,bytes) else name.encode()); os.makedirs(os.path.dirname(p),exist_ok=True); open(p,'xb').write(b)
def tar(items,fmt=tarfile.USTAR_FORMAT,enc='utf-8'):
    f=io.BytesIO(); t=tarfile.open(fileobj=f,mode='w',format=fmt,encoding=enc,errors='surrogateescape')
    for i in items:
        n,b=i[:2]; k=i[2] if len(i)>2 else {}
        x=tarfile.TarInfo(n); x.mtime=1600000000+len(n); x.mode=0o644
        for a,v in k.items(): setattr(x,a,v)
        if x.type in (tarfile.REGTYPE,tarfile.AREGTYPE): x.size=len(b)
        t.addfile(x,io.BytesIO(b))
    t.close(); return f.getvalue()
def gz(b,level=6,head=b'\x1f\x8b\x08\0\0\0\0\0\0\x03',strategy=0,mem=8,flush=()):
    c=zlib.compressobj(level,8,-15,mem,strategy); o=b''; a=0
    for q in flush: o+=c.compress(b[a:q])+c.flush(zlib.Z_SYNC_FLUSH); a=q
    return head+o+c.compress(b[a:])+c.flush()+struct.pack('<II',zlib.crc32(b),len(b)&0xffffffff)
def pkg(v,extra=()): return [('package/package.json',b'{\n "a": {"name":"no"},\n "name": "odd",\n "version": "%s"\n}\n'%v.encode()),('package/index.js',text(300,1)+text(3,v)),('package/lib/deep/x.js',text(80,2)),*extra]
for i,v in enumerate(['1.0.0-rc.1','1.0.0','1.9.0','1.10.0']): put('odd-%s.tgz'%v,gz(tar(pkg(v)),[9,6,1,4][i]))
b=tar(pkg('1.11.0'))
put('odd-1.11.0.tgz',gz(b,6,flush=(5000,len(b)-1024)))
put('odd-1.12.0.tgz',gz(b,6,strategy=zlib.Z_HUFFMAN_ONLY)); put('odd-1.13.0.tgz',gz(b,6,strategy=zlib.Z_FIXED)); put('odd-1.14.0.tgz',gz(b,0)); put('odd-1.15.0.tgz',gz(b,9,mem=1))
long='package/'+'/'.join(['directory%02d'%i for i in range(14)])+'/file.txt'
put('formats/pax.tgz',gz(tar(pkg('2.0.0',[(long,b'long'),('package/\u0438\u043c\u044f.txt','\u0440\u0443\u0441\u0441\u043a\u0438\u0439 \u0442\u0435\u043a\u0441\u0442\n'.encode()),('package/big',b'x'*70000)]),tarfile.PAX_FORMAT)))
put('formats/gnu.tgz',gz(tar(pkg('2.0.1',[(long,b'long')]),tarfile.GNU_FORMAT))); put('formats/ustar-long.tgz',gz(tar(pkg('2.0.2',[(long,b'long')]))))
L=tarfile
links=[('package/run',b'#!/bin/sh\n',{'mode':0o755}),('package/link',b'',{'type':L.SYMTYPE,'linkname':'run'}),('package/hard',b'',{'type':L.LNKTYPE,'linkname':'package/run'}),('package/empty',b''),('package/dir/',b'',{'type':L.DIRTYPE,'mode':0o755}),('package/pipe',b'',{'type':L.FIFOTYPE})]
put('formats/links.tgz',gz(tar(pkg('2.1.0',links))))
put('formats/twice.tgz',gz(tar(pkg('2.2.0',[('package/index.js',b'second one wins\n'),('package/index.js',b'third one wins\n')]))))
put('formats/owners.tgz',gz(tar(pkg('2.3.0',[('package/o%d'%i,b'o'*i,{'uid':1000+i,'gid':20,'uname':'somebody%d'%i,'gname':'staff','mtime':10**9+i*77}) for i in range(60)]))))
put('formats/evil.tgz',gz(tar([('../../etc/passwd',b'no'),('/abs/file',b'no'),('a/.git/config',b'no'),('a/b',b'file'),('a/b/c',b'file below a file'),('./a/./d',b'dots'),('ok.txt',b'ok')])))
put('formats/bytes.tgz',gz(tar([('package/\udcff\udcfe name\n2',b'odd name'),('package/a\\b',b'x')],tarfile.GNU_FORMAT)))
b=bytearray(tar(pkg('2.4.0'))); q=b.find(b'\0'*40,512+60); b[q+5]=7; put('formats/filling.tgz',gz(bytes(b)))
put('formats/no-end.tgz',gz(tar(pkg('2.5.0'))[:-10240+0] if False else tar(pkg('2.5.0')).rstrip(b'\0')))
put('formats/tail.tgz',gz(tar(pkg('2.6.0'))+b'something behind the tar'))
b=bytearray(tar([('package/v7',b'old')])); b[257:265]=b'\0'*8; b[148:156]=b' '*8; s=sum(b[:512]); b[148:156]=b'%6o\0 '%s; put('formats/v7.tgz',gz(bytes(b)))
b=bytearray(tar([('package/large-time',b'time')])); b[136:148]=b'\x80'+(2**35).to_bytes(11,'big'); b[148:156]=b' '*8; s=sum(b[:512]); b[148:156]=b'%06o\0 '%s; put('formats/base256.tgz',gz(bytes(b)))
put('formats/empty-tar.tgz',gz(b'\0'*10240)); put('formats/gz-of-nothing.gz',gz(b'')); put('formats/text.txt.gz',gz(text(500,5),9,b'\x1f\x8b\x08\x08\x01\x02\x03\x04\x02\x03text.txt\0'))
put('formats/extra-field.gz',gz(text(50,5),9,b'\x1f\x8b\x08\x1e\x01\x02\x03\x04\x02\x03\x04\0abcdname\0comment\0\x12\x34'))
put('formats/two-members.gz',gz(text(40,6))+gz(text(40,7))); put('formats/plain.tar',tar(pkg('3.0.0'))); put('formats/random.tar.gz',gz(tar([('r/random.bin',R.randbytes(200000))])))
def gem(v,sig):
    y=b'--- !ruby/object:Gem::Specification\nname: oddgem\nversion: !ruby/object:Gem::Version\n  version: %s\nplatform: ruby\n'%v.encode()+text(20,8)
    t=tar([('lib/odd.rb',text(200,9)+v.encode()),('README',text(30,3)),('ext/inner.tar.gz',gz(tar([('x/y',text(99,4))])))])
    m=gz(y,9,b'\x1f\x8b\x08\0\x99\x01\x02\x03\x02\x03'); a=gz(t,9,flush=(len(t),)); l=[('metadata.gz',m),('data.tar.gz',a),('checksums.yaml.gz',gz(b'---\nSHA256:\n  metadata.gz: %d\n'%zlib.crc32(m),9))]
    if sig: l+=[(n+'.sig',R.randbytes(256)) for n,_ in l[:]]
    return tar([(n,b,{'mode':0o444,'uname':'wheel','gname':'wheel'}) for n,b in l])
put('oddgem-0.1.gem',gem('0.1',0)); put('oddgem-0.2.gem',gem('0.2',1)); put('oddgem-0.10.gem',gem('0.10',1))
good=gz(tar(pkg('4.0.0')))
put('broken/cut.tgz',good[:len(good)//2]); x=bytearray(good); x[len(x)//2]^=0x55; put('broken/flipped.tgz',bytes(x)); x=bytearray(good); x[-6]^=1; put('broken/wrong-crc.tgz',bytes(x)); put('broken/garbage-behind.tgz',good+b'garbage'*20)
put('broken/head-only.tgz',good[:10]); put('broken/cut.gem',gem('9',0)[:3000]); put('broken/zero.tgz',b'')
put('other/README.md',text(40,11)); put('other/empty',b''); put('other/one-byte',b'x'); put('other/noise.bin',R.randbytes(150000)); put('other/large.txt',text(9000,12)); put('other/copy-of-odd.tgz',gz(tar(pkg('1.0.0')),6)); put('other/zeros',b'\0'*3000000)
put('same-name/a/x-1.0.tgz',gz(tar(pkg('5.0.0')))); put('same-name/b/x-1.0.tgz',gz(tar(pkg('5.0.1')))); put('\u0438\u043c\u0435\u043d\u0430/\u0444\u0430\u0439\u043b \u0441 \u043f\u0440\u043e\u0431\u0435\u043b\u043e\u043c.tgz',gz(tar(pkg('6.0.0')))); put(b'names/new\nline.tgz',gz(tar(pkg('6.0.1')))); put(b'names/\xff\xfe.tgz',gz(tar(pkg('6.0.2')))); put('names/-dash.tgz',good); put('.hidden',b'hidden')
import zipfile
def zp(items,seek=True,**k):
    f=io.BytesIO(); w=f if seek else type('S',(),{'write':lambda s,b:f.write(b),'flush':lambda s:None})()
    with zipfile.ZipFile(w,'w',zipfile.ZIP_DEFLATED,**k) as z:
        for n,b,*m in items:
            i=zipfile.ZipInfo(n,(2020,1,2,3,4,6)); i.compress_type=m[0] if m else zipfile.ZIP_DEFLATED; i.external_attr=0o755<<16; z.writestr(i,b)
    return f.getvalue()
def prog(v):   # a program: every version differs a little everywhere, as after a new build
    r=random.Random(77); b=bytearray(b'\x7fELF'+bytes(60)+r.randbytes(260000)); q=random.Random(v)
    for i in range(100,len(b)-4,97): b[i:i+3]=struct.pack('<I',(i*7+v*64)&0xffffff)[:3]
    b[50000:50000]=q.randbytes(200*v); return bytes(b)
for v in range(9): put('wheels/prog-1.%d-cp39-manylinux1_x86_64.whl'%v,zp([('prog/_c.so',prog(v)),('prog/__init__.py',text(50,20)+b'v%d'%v),('prog-1.%d.dist-info/RECORD'%v,text(9,v))]))
Z=[('a.txt',text(30,3)),('dir/',b''),('stored.bin',R.randbytes(3000),zipfile.ZIP_STORED),('empty',b''),('a.txt',b'twice')]
import warnings; warnings.simplefilter('ignore')
good=zp(Z); put('zips/plain.zip',good); put('zips/stream.zip',zp(Z,False)); put('zips/level1.zip',zp(Z,compresslevel=1)); put('zips/front.zip',b'#!/bin/sh\n'+good); put('zips/behind.zip',good+b'tail'); put('zips/cut.zip',good[:-30]); put('zips/none.zip',zp([]))
x=bytearray(good); x[60]^=8; put('zips/flipped.zip',bytes(x)); x=bytearray(good); x[16]^=8; put('zips/wrong-sum.zip',bytes(x)); put('zips/lzma.zip',zp([('x',text(50,4),zipfile.ZIP_LZMA)])); put('zips/in-zip.zip',zp([('inner.zip',good),('inner.tgz',gz(tar(pkg('7.0.0'))))]))
z=io.BytesIO(good); w=zipfile.ZipFile(z,'a'); w.comment=b'a comment PK'; w.close(); put('zips/comment.zip',z.getvalue())
print(sum(len(f) for _,_,f in os.walk(d)),'files')
