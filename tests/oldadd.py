#!/usr/bin/env python3
"""oldadd.py OLD NEW FOLDER WORK [ROUNDS] : additions by a dva before version 8, which does not look whether the archive still has its name, while NEW packs the archive anew again and again. FOLDER is only read.
OLD adds the files one by one. Every file that it reported as added must be in the archive; where it came too late it must have been refused. LOST: reported, but not there. NEW is run with --for-reading.
Another round counts what happens without the protection: the same with a NEW of version 8 as OLD2, if given in the environment as DVA_UNSAFE."""
import sys,os,subprocess,shutil,random,threading,time
old,new,src,w=sys.argv[1:5]; K=int(sys.argv[5]) if len(sys.argv)>5 else 10; os.makedirs(w+'/one'); names=sorted(os.listdir(src)); shutil.copy(src+'/'+names[0],w+'/one'); subprocess.run([new,'pack',w+'/one',w+'/a.dva',w+'/a.txt'],stdout=subprocess.DEVNULL,check=True); bad=0
run=lambda *a: subprocess.run(a,capture_output=True,text=True)
for tag,rp in [('protected',[new,'repack','--for-reading'])]+([('without the protection, version 8',[os.environ['DVA_UNSAFE'],'repack'])] if os.environ.get('DVA_UNSAFE') else []):
    lost=no=done=reps=other=0
    for i in range(K):
        b=w+'/b.dva'; shutil.copy(w+'/a.dva',b); over=[False]; n=[0]
        def again():
            while not over[0]: n[0]+=run(*rp,b).returncode==0; time.sleep(.4*random.random())
        th=threading.Thread(target=again); th.start(); told=[]
        for x in names[1:]:
            for k in range(20):  # refused: say it again
                r=run(old,'add',b,src,x)
                if r.returncode==0: told.append(x); break
                if 'not a dva archive' in r.stderr: no+=1
                else: other+=1; print(r.stderr)
        over[0]=True; th.join(); reps+=n[0]; have={l.split('\t')[0] for l in run(new,'list',b).stdout.splitlines()}; l=[x for x in told if x not in have]; lost+=len(l); done+=len(told); v=run(new,'verify',b).returncode
        if tag=='protected': bad+=len(l)+(v!=0)+(len(told)!=len(names)-1)
    print('%s: %d rounds, %d repacks, %d additions reported by the old program, %d times it was refused and told so, %d other errors, LOST %d'%(tag,K,reps,done,no,other,lost),flush=True)
print('ERRORS:',bad); sys.exit(bad>0)
