#!/usr/bin/env python3
"""import.py DL PACKAGE OUT : releases -> OUT/PACKAGE.git, one release = one commit with the files of the package (gem: data.tar.gz, npm: the .tgz without its first directory), tag = version.
OUT/PACKAGE.files: what must come back, straight from the packages, not from git: version, path, mode, SHA-1 of the git blob, length. OUT/PACKAGE.tar: all releases one after another, for one zstd frame.
Files are read in memory, nothing from a package is written to disk by its own name or run. Not kept: file times, owners, empty directories; modes as git has them (644, 755, link)."""
import zipfile,sys,tarfile,io,gzip,hashlib,subprocess,os,datetime,collections
dl,pk,out=sys.argv[1:4]; os.makedirs(out,exist_ok=True); g='%s/%s.git'%(out,pk)
rows=[l.rstrip('\n').split('\t') for l in open(dl+'/releases.tsv')]; rows=[r for r in rows if r[0]==pk]; npm=not rows[0][8].endswith('.gem'); whl=rows[0][8].endswith('.whl')
subprocess.run(['git','init','-q','--bare',g],check=True)
open(g+'/info/attributes','w').write('* -export-ignore -export-subst\n')   # git archive must give the files as they are
fi=subprocess.Popen(['git','-C',g,'-c','core.quotePath=false','fast-import','--quiet','--date-format=raw'],stdin=subprocess.PIPE); w=fi.stdin.write
man=open('%s/%s.files'%(out,pk),'wb'); big=tarfile.open('%s/%s.tar'%(out,pk),'w',format=tarfile.PAX_FORMAT)
seen=set(); odd=collections.Counter(); tot=uniq=nf=0; sizes=[]
def quote(p): return b'"'+b''.join(b'\\%03o'%c if c<32 or c>126 or c in b'"\\' else bytes([c]) for c in p)+b'"'
for r in rows:
    ver=r[2]; b=open('%s/%s/%s'%(dl,pk,r[8].rsplit('/',1)[1]),'rb').read()
    if whl:   # as if it had been a tar of the same files
        z=zipfile.ZipFile(io.BytesIO(b)); q=io.BytesIO(); t=tarfile.open(fileobj=q,mode='w',format=tarfile.PAX_FORMAT)
        for m in z.infolist():
            if m.is_dir(): continue
            d=z.read(m); i=tarfile.TarInfo('x/'+m.filename); i.size=len(d); i.mode=(m.external_attr>>16)&0o777; t.addfile(i,io.BytesIO(d))
        t.close(); b=gzip.compress(q.getvalue(),1)
    if not npm:
        t=tarfile.open(fileobj=io.BytesIO(b),mode='r:'); b=t.extractfile('data.tar.gz').read()
    raw=gzip.decompress(b); t=tarfile.open(fileobj=io.BytesIO(raw),mode='r:',encoding='utf-8',errors='surrogateescape'); f={}
    for m in t:
        p=m.name
        while p.startswith('./'): p=p[2:]
        if npm: p=p.split('/',1)[1] if '/' in p else ''
        parts=p.split('/')
        if m.isdir(): continue
        if not p or p.startswith('/') or any(x in ('','.','..') or x.lower()=='.git' for x in parts): odd['bad path '+repr(p)]+=1; continue
        k=p.encode('utf-8','surrogateescape')
        if m.issym(): mode,data=b'120000',m.linkname.encode('utf-8','surrogateescape'); odd['links']+=1
        elif m.isreg() or m.islnk(): mode,data=(b'100755' if m.mode&0o100 else b'100644'),t.extractfile(m).read()
        else: odd['kind %r'%m.type]+=1; continue
        if k in f: odd['twice in a package, the last one is taken']+=1
        f[k]=(mode,data)
    for k in list(f):   # a file and a directory of one name cannot both be
        q=k.split(b'/')
        for i in range(1,len(q)):
            if b'/'.join(q[:i]) in f: odd['file is also a directory %r'%k]+=1
    at=int(datetime.datetime.fromisoformat(r[3].replace('Z','+00:00')).timestamp()); lst=[]; n=0
    for k in sorted(f):
        mode,data=f[k]; h=hashlib.sha1(b'blob %d\0'%len(data)+data).hexdigest().encode(); lst.append((mode,h,k)); n+=len(data); nf+=1
        man.write(b'\t'.join((ver.encode(),k,mode,h,b'%d'%len(data)))+b'\n')
        if h not in seen: seen.add(h); uniq+=len(data); w(b'blob\noriginal-oid %s\ndata %d\n'%(h,len(data))+data+b'\n'); blob=h
        ti=tarfile.TarInfo('%s-%s/'%(pk,ver)+k.decode('utf-8','surrogateescape')); ti.mtime=at; ti.mode=0o755 if mode==b'100755' else 0o644
        if mode==b'120000': ti.type=tarfile.SYMTYPE; ti.linkname=data.decode('utf-8','surrogateescape'); big.addfile(ti)
        else: ti.size=len(data); big.addfile(ti,io.BytesIO(data))
    msg=('%s %s\n'%(pk,ver)).encode()
    w(b'commit refs/heads/main\ncommitter releases <releases@localhost> %d +0000\ndata %d\n'%(at,len(msg))+msg+b'deleteall\n'+b''.join(b'M %s %s %s\n'%(m,h,quote(k)) for m,h,k in lst)+b'\nreset refs/tags/%s\nfrom refs/heads/main\n\n'%ver.encode()); tot+=n; sizes.append((n,len(f)))
w(b'done\n') if False else None; fi.stdin.close(); assert fi.wait()==0; big.close(); man.close()
s=sorted(x[0] for x in sizes)
print(pk,len(rows),'releases,',nf,'files,',tot,'B, different contents',len(seen),uniq,'B; a release: median %d B, smallest %d, largest %d; releases with up to 3 files: %d;'%(s[len(s)//2],s[0],s[-1],sum(x[1]<=3 for x in sizes)),dict(odd))
