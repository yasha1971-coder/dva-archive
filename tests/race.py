#!/usr/bin/env python3
"""race.py DVA FOLDER WORK [ROUNDS] : additions of packages with a .tar.gz inside while the archive is packed anew again and again. Such an addition takes several steps, and a repack may come between them: the numbers it counts with are then wrong and it has to start again.
Every addition must end well, and check, verify and a last repack must agree with FOLDER, which is only read."""
import sys,os,subprocess,shutil,time,random
dva,src,w=sys.argv[1:4]; K=int(sys.argv[4]) if len(sys.argv)>4 else 4; R=random.Random(1); os.makedirs(w+'/one'); names=sorted(os.listdir(src)); shutil.copy(src+'/'+names[-1],w+'/one'); bad=n=m=0; os.environ['DVA_LAPS']='1'
run=lambda *a: subprocess.run((dva,)+a,capture_output=True,text=True); a,b,z=w+'/a.dva',w+'/b.dva',w+'/z.dva'; run('pack',w+'/one',a,a+'.txt'); run('pack',src,z,z+'.txt')
for i in range(K):
    shutil.copy(a,b); l=names[:-1]; R.shuffle(l); p=subprocess.Popen([dva,'add',b,src]+l,stdout=subprocess.PIPE,stderr=subprocess.PIPE,text=True)
    while p.poll() is None: time.sleep(.1*R.random()); r=run('repack','--for-reading',b); n+=r.returncode==0; bad+=r.returncode!=0
    o,e=p.communicate(); c=run('check',b,src).stdout.splitlines()[-1:]; v=run('verify',b).returncode; r=run('repack','--for-reading',b).returncode; same=open(b,'rb').read()==open(z,'rb').read(); ok=p.returncode==0 and c==['safe to delete'] and not v and not r and same; bad+=not ok
    m+=e.count('once more')
    if not ok: print('WRONG',p.returncode,e,c,v,r,same)
print('%d rounds, %d repacks while files were added, %d additions had to start again'%(K,n,m)); print('ERRORS:',bad); sys.exit(bad>0)
