#!/usr/bin/env python3
"""stop.py DVA STOP ARCHIVE OLD_FOLDER ALL_FOLDER FILE WORK [KILLS] [SEED] : an addition that is cut off must not harm what is in the archive.
ARCHIVE holds OLD_FOLDER; FILE is one more file, in ALL_FOLDER together with the old ones. Every time: a copy of the archive, an addition cut off, then
check against OLD_FOLDER must say "safe to delete" (or against ALL_FOLDER, when the new file is in already), a second addition of the file must go through, and check against ALL_FOLDER must say "safe to delete".
1. KILLS times kill -9 of the real program at a random moment. 2. the program ends in the middle of every write. 3. power cut at every operation, 6 times each (tests/stop.cc)."""
import sys,subprocess,random,shutil,os,time,signal
dva,stop,ar,old,al,f,w=sys.argv[1:8]; K=int(sys.argv[8]) if len(sys.argv)>8 else 100; R=random.Random(int(sys.argv[9]) if len(sys.argv)>9 else 1); os.makedirs(w,exist_ok=True); b=w+'/x.dva'; bad=0
run=lambda *a: subprocess.run(a,capture_output=True,text=True)
safe=lambda d: run(dva,'check',b,d).stdout.splitlines()[-1:]==['safe to delete']
def after(what):
    global bad
    names=run(dva,'list',b).stdout.splitlines(); there=any(l.split('\t')[0]==f for l in names); o=safe(al if there else old); size=os.path.getsize(b)
    r=run(dva,'add',b,al,f); n=safe(al); ok=o and r.returncode==0 and n; bad+=not ok
    if not ok: print('LOST',what,'old whole:',o,'second addition:',r.returncode,r.stderr.strip(),'all whole:',n)
    return there,size
def pause(p,i):  # half of the kills at any moment, half of them in the short time when the file changes
    if i%2: return time.sleep(T*(.1+.95*R.random()))
    was=os.stat(b).st_size
    while p.poll() is None and os.stat(b).st_size==was: pass
    time.sleep(W*1.2*R.random())
shutil.copy(ar,b); t=time.time(); run(dva,'add',b,al,f); T=time.time()-t; done=os.path.getsize(b); shutil.copy(ar,b); p=subprocess.Popen([dva,'add',b,al,f],stdout=subprocess.DEVNULL); was=os.stat(b).st_size
while os.stat(b).st_size==was: pass
t=time.time(); p.wait(); W=time.time()-t; t=time.time(); before=late=mid=0
for i in range(K):
    shutil.copy(ar,b); p=subprocess.Popen([dva,'add',b,al,f],stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL); pause(p,i); p.send_signal(signal.SIGKILL); p.wait()
    there,size=after('kill %d'%i); late+=there; mid+=size not in (done,os.path.getsize(ar)); before+=not there
print('kill -9 at a random moment: %d; the file was not in yet %d, was in %d; the archive file was in between (longer than before and after) %d; lost %d (%.0f s)'%(K,before,late,mid,bad,time.time()-t))
for mode,reps in (('kill',3),('power',6)):
    n=0; had=bad; i=0; t=time.time()
    while True:
        over=False
        for q in range(reps):
            shutil.copy(ar,b); r=run(stop,b,al,f,mode,str(i),str(R.randrange(1<<60)))
            if r.returncode==0: over=True; break
            if r.returncode!=9: print('ERROR',r.stderr); bad+=1
            n+=1; after('%s %d'%(mode,i))
        if over: break
        i+=1
    print('%s: %d operations, cut off %d times, lost %d (%.0f s)'%(mode,i,n,bad-had,time.time()-t))
print('ERRORS:',bad); sys.exit(bad>0)
