#!/usr/bin/env python3
"""damage.py DVA FOLDER WORK [COPIES] [SEED] : is "safe to delete" ever written when it must not be?
1. damaged copies of the archive: one changed bit behind the state records, a cut end, 4 KiB of zeros. check must refuse every one of them. Bytes added at the end are not part of the archive: check must still allow it, and say so.
2. the same bit changes with the seal at the end made right again, so that the deeper checks have to notice: get of every original must give the right bytes or an error, never wrong bytes.
3. a changed folder. 4. pack killed at any moment, and a full disk. FOLDER is only read; changed copies live in WORK."""
import zlib,sys,os,subprocess,random,hashlib,shutil,time,signal
dva,src,work=sys.argv[1:4]; N=int(sys.argv[4]) if len(sys.argv)>4 else 400; R=random.Random(int(sys.argv[5]) if len(sys.argv)>5 else 1)
os.makedirs(work); ok_words='safe to delete'
def run(*a): p=subprocess.run([dva,*a],capture_output=True); return p.returncode,p.stdout.decode(errors='replace')
def says(r): return r[0]==0 or any(l.strip()==ok_words for l in r[1].splitlines())
def num(b,p):
    r=s=0
    while True:
        r|=(b[p]&127)<<s; s+=7; p+=1
        if b[p-1]<128: return r,p
def seal(b):  # makes the seal right again (FORMAT.md, parts 2 and 3)
    s=max((b[8+32*i:40+32*i] for i in (0,1) if int.from_bytes(b[32+32*i:36+32*i],'little')==zlib.crc32(b[8+32*i:32+32*i])),key=lambda s:int.from_bytes(s[:8],'little'),default=None)
    if s is None: return
    a=int.from_bytes(s[8:16],'little'); e=a+int.from_bytes(s[16:20],'little')
    try: v,p=num(b,a); T,p=num(b,p); J,p=num(b,p)
    except IndexError: return
    if v==7 and T+J<=e<=len(b)-32: b[e:e+32]=hashlib.sha256(b[72:T]+b[T+J:e]+s).digest()
def tree(d): return {os.path.relpath(os.path.join(p,f),d.encode()):hashlib.sha256(open(os.path.join(p,f),'rb').read()).digest() for p,_,l in os.walk(d.encode()) for f in l}
before=tree(src); ar=work+'/a.dva'; assert run('pack',src,ar,work+'/a.txt')[0]==0; good=open(ar,'rb').read(); r=run('check',ar,src); assert r[0]==0 and says(r); L=len(good)
bad=work+'/b.dva'; wrong=more=0; t=time.time()
for i in range(N):
    b=bytearray(good); k=i%5
    if k<2: b[R.randrange(72,L)]^=1<<R.randrange(8)
    elif k==2: del b[R.randrange(L):]
    elif k==3: b+=R.randbytes(R.randint(1,50))
    else: p=R.randrange(72,L); z=bytes(min(4096,L-p)); b[p:p+len(z)]=z if any(b[p:p+len(z)]) else b'\1'*len(z)
    open(bad,'wb').write(b); q=run('check',bad,src)
    if k==3: more+=1; wrong+=not says(q) or 'do not belong to it' not in q[1]
    else: wrong+=says(q)
print('damaged archives: %d, and %d with bytes added behind the end; wrong answers %d (%.0f s)'%(N-more,more,wrong,time.time()-t)); total=wrong
names=[n for n in before]; t=time.time(); silent=refused=same=0
for i in range(N):
    b=bytearray(good); b[R.randrange(L-40)]^=1<<R.randrange(8); seal(b); open(bad,'wb').write(b); r=run('check',bad,src)
    if says(r): same+=1
    else: refused+=1
    for n in R.sample(names,2):
        g=subprocess.run([dva.encode(),b'get',bad.encode(),n],capture_output=True)
        if g.returncode==0 and hashlib.sha256(g.stdout).digest()!=before[n]: silent+=1
print('one bit changed under a right seal: %d; refused %d, everything still came back byte by byte %d; get gave wrong bytes: %d of %d (%.0f s)'%(N,refused,same,silent,2*N,time.time()-t)); total+=silent
def folder(what,f):
    d=work+'/f'; shutil.rmtree(d,ignore_errors=True); shutil.copytree(src,d,symlinks=True); a=f(d) or ar; r=run('check',a,d); s=says(r); print('folder, %s: %s'%(what,'ALLOWED' if s else 'refused')); return s
first=sorted(n for n in names if before[n]!=hashlib.sha256(b'').digest())[0].decode()
def flip(d):
    p=d+'/'+first; s=os.stat(p); b=bytearray(open(p,'rb').read()); b[-1]^=1; open(p,'wb').write(b); os.utime(p,ns=(s.st_atime_ns,s.st_mtime_ns))
def inside(d): shutil.copy(ar,d+'/a.dva'); return d+'/a.dva'
def empty(d): shutil.rmtree(d); os.mkdir(d)
assert not folder('as it is',lambda d:None)==False
for w,f in [('one byte changed, same time',flip),('a file is missing',lambda d:os.remove(d+'/'+first)),('a file more',lambda d:open(d+'/more.tgz','w').close()),('a file renamed',lambda d:os.rename(d+'/'+first,d+'/renamed')),
    ('a link',lambda d:os.symlink('/etc/hostname',d+'/link')),('a file replaced by a link to its copy',lambda d:(os.rename(d+'/'+first,work+'/x'),os.symlink(os.path.abspath(work+'/x'),d+'/'+first))[2:] and None),('a named pipe',lambda d:os.mkfifo(d+'/pipe')),('the archive inside',inside),('empty',empty),('no folder',lambda d:shutil.rmtree(d))]:
    if os.path.lexists(work+'/x'): os.remove(work+'/x')
    total+=folder(w,f)
r=run('check',work+'/none.dva',src); print('no archive:','ALLOWED' if says(r) else 'refused'); total+=says(r)
print('pack over an archive that is there: exit',run('pack',src,ar,work+'/c.txt')[0],'- unchanged' if open(ar,'rb').read()==good else '- CHANGED'); total+=open(ar,'rb').read()!=good
t=time.time(); run('pack',src,work+'/t.dva',work+'/t.txt'); T=time.time()-t; there=0; K=60
for i in range(K):
    for x in ('t.dva','t.txt','t.dva.new'):
        if os.path.exists(work+'/'+x): os.remove(work+'/'+x)
    p=subprocess.Popen([dva,'pack',src,work+'/t.dva',work+'/t.txt'],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL); time.sleep(T*1.15*(i+R.random())/K); p.send_signal(signal.SIGKILL); p.wait(); r=run('check',work+'/t.dva',src); e=os.path.exists(work+'/t.dva'); there+=e
    if says(r)!=e: total+=1; print('after a kill: archive there %s, check says %s'%(e,says(r)))
    if not e and os.path.exists(work+'/t.dva.new'): total+=says(run('check',work+'/t.dva.new',src)) and open(work+'/t.dva.new','rb').read()!=good
r=run('pack',src,work+'/t2.dva',work+'/t2.txt'); print('pack killed %d times: archive had its name %d times and was whole each time; the next pack: exit %d'%(K,there,r[0])); total+=r[0]!=0
m=work+'/small'; os.mkdir(m)
if subprocess.run(['mount','-t','tmpfs','-o','size=%dk'%(L//2048),'none',m],capture_output=True).returncode==0:
    r=run('pack',src,m+'/a.dva',work+'/s.txt'); print('disk full: exit',r[0],'archive there:',os.path.exists(m+'/a.dva')); total+=os.path.exists(m+'/a.dva') or r[0]==0; subprocess.run(['umount',m])
else: print('disk full: not tried, no right to mount')
print('folder untouched:',tree(src)==before); total+=tree(src)!=before; print('ERRORS:',total); sys.exit(total>0)
