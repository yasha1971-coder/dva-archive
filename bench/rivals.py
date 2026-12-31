#!/usr/bin/env python3
"""rivals.py DVA RELEASES DL PACKAGE N WORK [BORG_CMD] [RESTIC] : git, borg and restic get the same releases in the same order as dva add: all but the last N first, then N one by one.
Timed: the commands named below, one after another, with the files (and for the unpacked ways the unpacked release) already on the disk. Sizes after 0, 20 and N additions.
git: "git add -A" + "git commit" of the unpacked release; size of a copy after "git gc --aggressive --prune=now" (.pack + .idx). borg create --compression zstd,19, restic backup --compression max: once with the original file, once with the unpacked release; size: all files of the repository."""
import sys,subprocess,os,shutil,time,statistics as st,json,shlex
dva,rel,dl,p,N,w=sys.argv[1:7]; N=int(N); borg=shlex.split(sys.argv[7]) if len(sys.argv)>7 else ['borg']; restic=sys.argv[8] if len(sys.argv)>8 else 'restic'; git='/usr/bin/git'
os.makedirs(w,exist_ok=True); w=os.path.abspath(w); dl=os.path.abspath(dl)
names=[l.rstrip('\n').split('\t')[8].rsplit('/',1)[1] for l in open(rel) if l.split('\t')[0]==p]; new=names[-N:]
env=dict(os.environ,BORG_UNKNOWN_UNENCRYPTED_REPO_ACCESS_IS_OK='yes',BORG_BASE_DIR=w+'/borgbase',RESTIC_CACHE_DIR=w+'/resticcache',GIT_AUTHOR_NAME='a',GIT_AUTHOR_EMAIL='a@a',GIT_COMMITTER_NAME='a',GIT_COMMITTER_EMAIL='a@a',GIT_CONFIG_GLOBAL='/dev/null')
def run(*a,cwd=None): subprocess.run(a,check=True,cwd=cwd,env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
def size(d): return sum(os.path.getsize(os.path.join(q,f)) for q,_,l in os.walk(d) for f in l)
ar=w+'/all.dva'
if not os.path.exists(ar): run(dva,'pack',dl+'/'+p,ar,w+'/all.txt')
u=w+'/unpacked'
if not os.path.exists(u):
    for n in names: d=u+'/'+n; os.makedirs(d); subprocess.run('%s tar %s %s | tar x --no-same-permissions -C %s'%tuple(map(shlex.quote,(dva,ar,n,d))),shell=True,check=True)
def measure(what,base,add,sz):
    base(); s=[sz()]; t=[]
    for i,n in enumerate(new):
        a=time.time(); add(n); t.append(time.time()-a)
        if i+1 in (20,N): s.append(sz())
    t.sort(); print('%s\t%s\tmedian %.2f\tp99 %.2f\tsize %s'%(p,what,st.median(t),t[int(len(t)*.99)-1],' '.join(map(str,s))),flush=True)
g=w+'/g.git'
def gadd(n): run(git,'--git-dir='+g,'--work-tree='+u+'/'+n,'add','-A','-f','.',cwd=u+'/'+n); run(git,'--git-dir='+g,'--work-tree='+u+'/'+n,'commit','-q','--allow-empty','--no-gpg-sign','-m',n)
def ginit(): run(git,'init','-q','--bare',g); run(git,'--git-dir='+g,'config','gc.auto','0'); run(git,'--git-dir='+g,'config','core.bare','false'); [gadd(n) for n in names[:-N]]; run(git,'--git-dir='+g,'gc','--aggressive','--prune=now','--quiet')
gt=[]
def gsize(): shutil.rmtree(w+'/c.git',ignore_errors=True); shutil.copytree(g,w+'/c.git'); a=time.time(); run(git,'--git-dir='+w+'/c.git','gc','--aggressive','--prune=now','--quiet'); gt.append(time.time()-a); q=w+'/c.git/objects/pack/'; return sum(os.path.getsize(q+f) for f in os.listdir(q) if f.endswith(('.pack','.idx')))
measure('git commit, unpacked',ginit,gadd,gsize); print('%s\tgit gc --aggressive: %s s'%(p,' '.join('%.1f'%x for x in gt)))
for what,src,where in (('original',dl+'/'+p,lambda n:[n]),('unpacked',u,lambda n:[n])):
    r=w+'/borg-'+what
    measure('borg, '+what,lambda:(run(*borg,'init','-e','none',r),run(*borg,'create','--compression','zstd,19',r+'::base',*names[:-N],cwd=src)),lambda n:run(*borg,'create','--compression','zstd,19',r+'::'+n,n,cwd=src),lambda:size(r))
    q=w+'/restic-'+what; R=[restic,'-r',q,'--insecure-no-password']
    measure('restic, '+what,lambda:(run(*R,'init'),run(*R,'backup','--compression','max',*names[:-N],cwd=src)),lambda n:run(*R,'backup','--compression','max',n,cwd=src),lambda:size(q))
    if what=='original':
        n=new[-1]; os.makedirs(w+'/back',exist_ok=True); run(*borg,'extract',r+'::'+n,cwd=w+'/back'); a=open(w+'/back/'+n,'rb').read()==open(src+'/'+n,'rb').read(); os.remove(w+'/back/'+n); run(*R,'restore','latest','--target',w+'/back'); b=[os.path.join(x,n) for x,_,l in os.walk(w+'/back') if n in l]; print('%s\tthe last original back byte for byte: borg %s, restic %s'%(p,a,open(b[0],'rb').read()==open(src+'/'+n,'rb').read()))
