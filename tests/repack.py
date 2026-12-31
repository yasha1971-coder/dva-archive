#!/usr/bin/env python3
"""repack.py DVA STOP FOLDER WORK [KILLS] [SEED] : tests of `dva repack`. FOLDER: some ten packages, it is only read; STOP: tests/stop.cc, built.
An archive is packed of the first two files, the others are added one by one. Then, every time with a copy of it:
0. without --for-reading repack never makes an archive larger: a larger or equal new one is thrown away, the old one stays to the byte and dva says so; a smaller one is taken.
1. repack --for-reading gives the very bytes of `dva pack` of the whole folder, usual and --small; through a symbolic link, too; the mode of the file stays; a second repack changes nothing.
2. KILLS times kill -9 at a random moment; the end in the middle of every write; power cut at every operation, 6 times each. After each the archive must be, byte for byte, the old one or the new one, and the next repack must go through and leave nothing behind.
3. one bit changed: the archive must be refused and stay as it is. A foreign ARCHIVE.repack is not touched.
4. additions and repacks at the same time: every file that was reported as added must be there, and check must say "safe to delete"."""
import sys,os,subprocess,random,shutil,time,signal
dva,stop,src,w=sys.argv[1:5]; RP=('repack','--for-reading'); K=int(sys.argv[5]) if len(sys.argv)>5 else 60; R=random.Random(int(sys.argv[6]) if len(sys.argv)>6 else 1); os.makedirs(w); bad=0
names=sorted(os.listdir(src)); run=lambda *a: subprocess.run(a,capture_output=True,text=True); rd=lambda p: open(p,'rb').read()
def expect(what,ok):
    global bad
    bad+=not ok; print('%s: %s'%(what,'right' if ok else 'WRONG'),flush=True)
safe=lambda a: run(dva,'check',a,src).stdout.splitlines()[-1:]==['safe to delete']
d=w+'/two'; os.makedirs(d); [shutil.copy(src+'/'+n,d) for n in names[:2]]; b=w+'/x.dva'; t=b+'.repack'
for m in ([],['--small']):
    a=w+'/old%d.dva'%len(m); z=w+'/all%d.dva'%len(m); run(dva,'pack',*m,d,a,a+'.txt'); run(dva,'pack',*m,src,z,z+'.txt')
    for n in names[2:]: assert run(dva,'add',a,src,n).returncode==0,n
    shutil.copy(a,b); os.chmod(b,0o640); r=run(dva,*RP,b); expect('repack %s: %d -> %d B, the bytes of pack'%(' '.join(m),os.path.getsize(a),os.path.getsize(b)),r.returncode==0 and rd(b)==rd(z) and safe(b) and not os.path.exists(t)); expect('the mode stays',os.stat(b).st_mode&0o777==0o640)
    r=run(dva,*RP,b); expect('once more changes nothing',r.returncode==0 and rd(b)==rd(z))
    shutil.copy(a,b); l=w+'/link'; os.path.lexists(l) and os.unlink(l); os.symlink('x.dva',l); r=run(dva,*RP,l); expect('through a symbolic link',r.returncode==0 and os.path.islink(l) and rd(b)==rd(z)); r=run(dva,'verify',b); expect('verify',r.returncode==0)
for m in (0,1):
    a,z='%s/old%d.dva'%(w,m),'%s/all%d.dva'%(w,m)
    shutil.copy(a,b); q=os.stat(b); r=run(dva,'repack',b); less=os.path.getsize(z)<os.path.getsize(a)
    expect('repack without the key, %d -> %d B: %s'%(os.path.getsize(a),os.path.getsize(z),'the smaller one is taken' if less else 'the old one stays'),r.returncode==0 and rd(b)==rd(z if less else a) and ('stays as it is' in r.stdout)==(not less) and (less or os.stat(b).st_ino==q.st_ino and os.stat(b).st_mtime_ns==q.st_mtime_ns) and not os.path.exists(t))
    shutil.copy(z,b); q=os.stat(b); r=run(dva,'repack',b); expect('the same size: the old one stays',r.returncode==0 and 'stays as it is' in r.stdout and rd(b)==rd(z) and os.stat(b).st_ino==q.st_ino and not os.path.exists(t))
    big=rd(z)+b'\0'*(os.path.getsize(a)); open(b,'wb').write(big); r=run(dva,'repack',b); expect('leftovers behind the archive make it larger than the new one: it is taken',r.returncode==0 and rd(b)==rd(z))
shutil.copy(w+'/all0.dva',b); q=os.stat(b); r=subprocess.run((dva,'repack',b),capture_output=True,text=True,env=dict(os.environ,DVA_TUNE='wtext=8,gain=1,kin=0,level=3')); expect('packed anew it would be larger (%s): the old one stays'%r.stdout.split('(')[-1].split(')')[0],r.returncode==0 and 'stays as it is' in r.stdout and '(+' in r.stdout and rd(b)==rd(w+'/all0.dva') and os.stat(b).st_ino==q.st_ino and not os.path.exists(t))
old,new=rd(w+'/old0.dva'),rd(w+'/all0.dva')
cnt={'old':0,'new':0}
def after(what):
    global bad
    x=rd(b); s='old' if x==old else 'new' if x==new else 'LOST'; cnt[s]=cnt.get(s,0)+1; r=run(dva,*RP,b); ok=s!='LOST' and r.returncode==0 and rd(b)==new and not os.path.exists(t); bad+=not ok
    if not ok: print('LOST',what,s,r.stderr)
def fresh(): shutil.copy(w+'/old0.dva',b); os.path.exists(t) and os.unlink(t)
fresh(); q=time.time(); run(dva,*RP,b); T=time.time()-q; rest=0
for i in range(K):
    fresh(); p=subprocess.Popen([dva,*RP,b],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL); time.sleep(T*(.02+1.02*R.random())); p.send_signal(signal.SIGKILL); p.wait(); rest+=os.path.exists(t); after('kill %d'%i)
print('kill -9 at a random moment: %d; archive as before %d, new %d; an unfinished file was left %d times and did no harm; errors %d'%(K,cnt['old'],cnt['new'],rest,bad),flush=True)
for mode,reps in (('kill',3),('power',6)):
    n=i=0; cnt={'old':0,'new':0}; had=bad
    while True:
        over=False
        for k in range(reps):
            fresh(); r=run(stop,b,'repack','-',mode,str(i),str(R.randrange(1<<60)))
            if r.returncode==0: over=True; break
            if r.returncode!=9: print('ERROR',r.returncode,r.stderr); bad+=1
            n+=1; after('%s %d'%(mode,i))
        if over: break
        i+=1
    print('%s: %d operations, cut off %d times: as before %d, new %d; errors %d'%(mode,i,n,cnt['old'],cnt['new'],bad-had),flush=True)
no=0
for i in range(40):
    x=bytearray(old); x[R.randrange(72,len(x))]^=1<<R.randrange(8); fresh(); open(b,'wb').write(x); r=run(dva,*RP,b); ok=r.returncode==1 and rd(b)==bytes(x) and not os.path.exists(t); no+=ok; bad+=not ok
print('one bit changed: %d of 40 refused, the archive as it was'%no,flush=True)
fresh(); open(t,'wb').write(b'my own file'); r=run(dva,*RP,b); expect('a foreign file of this name is not touched',r.returncode==1 and rd(t)==b'my own file' and rd(b)==old); os.unlink(t)
lost=both=0
for i in range(12):
    shutil.copy(w+'/two.dva',b) if os.path.exists(w+'/two.dva') else (run(dva,'pack',d,w+'/two.dva',w+'/two.txt'),shutil.copy(w+'/two.dva',b)); l=names[2:]; R.shuffle(l)
    p=[subprocess.Popen([dva,'add',b,src]+l[k::2],stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True) for k in range(2)]; ok=0
    while any(x.poll() is None for x in p): time.sleep(.2*R.random()); r=run(dva,*RP,b); ok+=r.returncode==0
    e=[x.communicate() for x in p]; both+=ok; g=not any(x.returncode for x in p) and safe(b) and run(dva,'verify',b).returncode==0 and not os.path.exists(t); lost+=not g; bad+=not g
    if not g: print('LOST',e,run(dva,'check',b,src).stdout)
print('two additions of many files and repacks at the same time, 12 rounds with %d repacks: %d wrong'%(both,lost)); print('ERRORS:',bad); sys.exit(bad>0)
