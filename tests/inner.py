#!/usr/bin/env python3
"""inner.py DVA FOLDER WORK : --keep-inner and the usual way, mixed. FOLDER: packages, some of them with a .tar.gz inside. The first half is packed, the rest is added, in all four mixtures and with --small;
every time check must say "safe to delete", `dva tar` of every file must give the same tar as in the archive packed the usual way, but for the first 1024 bytes: there stands the number of the commit, which counts the originals in the archive, and unknown options must be refused.
The archive remembers the key: an addition without it gives the same bytes as one with it, and repack gives the bytes of pack with it; so does `repack --keep-inner` of an archive that was packed the usual way. FOLDER is only read."""
import sys,os,subprocess,shutil,hashlib
dva,src,w=sys.argv[1:4]; os.makedirs(w); names=sorted(os.listdir(src)); half=w+'/half'; os.makedirs(half); bad=0
for n in names[::2]: shutil.copy(src+'/'+n,half+'/'+n)
run=lambda *a: subprocess.run((dva,)+a,capture_output=True)
def tars(a): return [hashlib.sha256(run('tar',a,n).stdout[1024:]).hexdigest() for n in names]
want=None
for small in ([],['--small']):
    for p in ([],['--keep-inner']):
        for q in ([],['--keep-inner']):
            a='%s/%d%d%d.dva'%(w,len(small),len(p),len(q)); r=run('pack',*small,*p,half,a,a+'.txt'); s=run('add',*q,a,src); c=run('check',a,src).stdout.decode().splitlines()[-1:]; t=tars(a); want=want or t
            ok=not r.returncode and not s.returncode and c==['safe to delete'] and t==want; bad+=not ok
            print('pack %s, add %s: %d B, %s'%(' '.join(small+p) or '-',' '.join(q) or '-',os.path.getsize(a),'right' if ok else 'WRONG'))
rd=lambda p: open(p,'rb').read()
def expect(what,ok):
    global bad
    bad+=not ok; print('%s: %s'%(what,'right' if ok else 'WRONG'),flush=True)
for small in ([],['--small']):
    k=len(small); expect('%s the archive remembers the key'%' '.join(small),rd('%s/%d10.dva'%(w,k))==rd('%s/%d11.dva'%(w,k)))
    full=[]
    for p in ([],['--keep-inner']): full.append('%s/full%d%d.dva'%(w,k,len(p))); run('pack',*small,*p,src,full[-1],full[-1]+'.txt')
    for x,key,f in (('%d00'%k,[],full[0]),('%d01'%k,[],full[1]),('%d10'%k,[],full[1]),('%d00'%k,['--keep-inner'],full[1])):
        a=w+'/r.dva'; shutil.copy('%s/%s.dva'%(w,x),a); r=run('repack','--for-reading',*key,a); expect('repack %s of %s: %d B, the bytes of pack'%(' '.join(key),x,os.path.getsize(a)),r.returncode==0 and rd(a)==rd(f))
for a in (('pack','--keepinner',src,w+'/n.dva',w+'/n.txt'),('add','--small',w+'/000.dva',src),('pack','--keep-inner',src,w+'/n.dva')):
    r=run(*a); ok=r.returncode==2 and not os.path.exists(w+'/n.dva'); bad+=not ok; print('dva',' '.join(x if x[0]=='-' or x in('pack','add') else '...' for x in a),': refused' if ok else ': WRONG')
print('ERRORS:',bad); sys.exit(bad>0)
