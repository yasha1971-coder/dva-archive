#!/usr/bin/env python3
"""more.py DVA FOLDER WORK [SEED] : additions of every file of FOLDER (tests/odd.py makes strange ones), one by one and in a random order, to an archive of one file; in both modes.
Then: the same file again, another file of the same name, four additions at the same time, a damaged archive. FOLDER is only read."""
import sys,os,subprocess,random,shutil
dva,src,w=sys.argv[1:4]; R=random.Random(int(sys.argv[4]) if len(sys.argv)>4 else 1); os.makedirs(w); bad=0; src=src.encode(); w=w.encode()
names=[os.path.relpath(os.path.join(p,f),src) for p,_,l in os.walk(src) for f in l]
run=lambda *a: subprocess.run((dva,)+a,capture_output=True)
def put(d,n): q=os.path.join(d,n); os.makedirs(os.path.dirname(q),exist_ok=True); shutil.copy(os.path.join(src,n),q)
def expect(what,ok):
    global bad
    bad+=not ok; print('%s: %s'%(what,'right' if ok else 'WRONG'))
safe=lambda a,d: run('check',a,d).stdout.splitlines()[-1:]==[b'safe to delete']
for mode in ([],['--small']):
    l=names[:]; R.shuffle(l); tag=b'small' if mode else b'fast'; d=w+b'/first-'+tag; put(d,l[0]); a=w+b'/'+tag+b'.dva'; run('pack',*mode,d,a,a+b'.txt'); n=0
    for x in l[1:]: r=run('add',a,src,x); n+=r.returncode==0 or print(x,r.stderr)
    expect('%s: %d of %d files added one by one, check'%(tag.decode(),n,len(l)-1),n==len(l)-1 and safe(a,src))
    r=run('verify',a); expect('verify',r.returncode==0)
    big=[x for x in names if os.path.getsize(os.path.join(src,x))>100][0]; o=open(a,'rb').read(); r=run('add',a,src,big); expect('the same file again changes nothing',r.returncode==0 and open(a,'rb').read()==o)
    e=w+b'/other-'+tag; put(e,big); open(os.path.join(e,big),'ab').write(b'x'); r=run('add',a,e,big); expect('another file of the same name is refused',r.returncode==1 and open(a,'rb').read()==o)
a=w+b'/four.dva'; d=w+b'/first-four'; put(d,names[0]); run('pack',d,a,a+b'.txt'); p=[subprocess.Popen([dva,'add',a,src]+names[1+i::4],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL) for i in range(4)]; c=[x.wait() for x in p]; expect('four additions at the same time',not any(c) and safe(a,src))
good=open(w+b'/first-four/'+names[0],'rb').read(); d=w+b'/first-hurt'; [put(d,x) for x in names[:-1]]; a=w+b'/hurt.dva'; run('pack',d,a,a+b'.txt'); o=open(a,'rb').read(); no=late=0
for i in range(60):
    b=bytearray(o); b[R.randrange(72,len(b))]^=1<<R.randrange(8); open(a,'wb').write(b); r=run('add',a,src,names[-1])
    if r.returncode: no+=1; bad+=open(a,'rb').read()!=bytes(b)
    else: late+=1; bad+=safe(a,src)
print('one bit changed, then an addition: %d refused, the archive as it was; %d added, and check refuses the archive all the same'%(no,late)); print('ERRORS:',bad); sys.exit(bad>0)
