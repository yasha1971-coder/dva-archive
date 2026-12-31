#!/usr/bin/env python3
"""fetch.py OUT npm:NAME|gem:NAME|pypi:NAME ... : lists and downloads every release of these packages (platform ruby for gems; for pypi one wheel of each release: manylinux x86_64, the newest CPython X.Y it was built for, no free-threaded or abi3 builds), checks each file against the registry, writes OUT/releases.tsv.
fetch.py OUT --list releases.tsv [NAME...] : downloads exactly the releases of an earlier list (of these packages, or all) and checks them against its SHA-256; use it to repeat the measurements.
Rule: every release that the registry lists today, pre-releases included (yanked ones are not listed). Order: day and time of publication; for gems that
rubygems.org got before 2010 (imported in bulk, in no order) the build time instead; then the version text.
Columns: package, place in the order, version, time, bytes of the file, SHA-256 of the file, pre-release, what was checked, address."""
import json,sys,os,re,hashlib,base64,subprocess,concurrent.futures as cf
out=sys.argv[1]; os.makedirs(out,exist_ok=True)
def curl(url,to): subprocess.run(['curl','-sSfL','--retry','4','--retry-all-errors','-o',to+'.part',url],check=True); os.rename(to+'.part',to)
if sys.argv[2:3]==['--list']:
    rows=[l.rstrip('\n').split('\t') for l in open(sys.argv[3])]; rows=[r for r in rows if not sys.argv[4:] or r[0] in sys.argv[4:]]
    def again(r):
        os.makedirs(out+'/'+r[0],exist_ok=True); f='%s/%s/%s'%(out,r[0],r[8].rsplit('/',1)[1])
        if not os.path.exists(f): curl(r[8],f)
        assert hashlib.sha256(open(f,'rb').read()).hexdigest()==r[5],f
    with cf.ThreadPoolExecutor(8) as ex: list(ex.map(again,rows))
    open(out+'/releases.tsv','w').write(''.join('\t'.join(r)+'\n' for r in rows)); print(len(rows),'releases, every SHA-256 as in the list'); sys.exit()
rows=[]
ask=[x.split(':',1) for x in sys.argv[2:]]; kind={n:k for k,n in ask}
for k,p in ask:
    npm=k=='npm'; j='%s/%s.json'%(out,p); os.makedirs('%s/%s'%(out,p),exist_ok=True)
    if not os.path.exists(j): curl({'npm':'https://registry.npmjs.org/%s','gem':'https://rubygems.org/api/v1/versions/%s.json','pypi':'https://pypi.org/pypi/%s/json'}[k]%p,j)
    d=json.load(open(j)); l=[]
    if npm:
        for v,x in d['versions'].items(): l.append((d['time'][v],v,'-' in v,x['dist']['tarball'],x['dist']))
    elif k=='pypi':
        for v,q in d['releases'].items():
            w=[]
            for x in q:
                m=re.fullmatch(r'[^-]+-[^-]+-cp3(\d+)-cp3\d+m?-(\S*manylinux\S*x86_64)\.whl',x['filename'])
                if m and not x['yanked']: w.append((int(m[1]),x['filename'],x))
            if w: x=max(w,key=lambda y:y[:2])[2]; l.append((x['upload_time_iso_8601'],x['filename'][:-4].split('-',1)[1],bool(re.search('[a-z]',v)),x['url'],x['digests']['sha256']))
    else:
        for x in d:
            if x['platform']=='ruby': l.append((x['built_at'] if x['created_at']<'2010' else x['created_at'],x['number'],x['prerelease'],'https://rubygems.org/downloads/%s-%s.gem'%(p,x['number']),x['sha']))
    l.sort(key=lambda r:r[:2])
    for i,r in enumerate(l): rows.append((p,i)+r)
def one(r):
    p,i,t,v,pre,url,want=r; f='%s/%s/%s'%(out,p,url.rsplit('/',1)[1])
    if not os.path.exists(f): curl(url,f)
    b=open(f,'rb').read(); h=hashlib.sha256(b).hexdigest(); how='SHA-256 of '+{'pypi':'PyPI'}.get(kind[p],'rubygems.org')
    if kind[p]=='npm':
        assert hashlib.sha1(b).hexdigest()==want['shasum'],f; how='SHA-1 of npm'
        if want.get('integrity'): a,q=want['integrity'].split('-',1); assert base64.b64encode(hashlib.new(a,b).digest()).decode()==q,f; how+=' and '+a
    else: assert h==want,(f,h,want)
    return '\t'.join(map(str,(p,i,v,t,len(b),h,'pre' if pre else 'release',how,url)))
with cf.ThreadPoolExecutor(8) as ex: res=list(ex.map(one,rows))
open(out+'/releases.tsv','w').write('\n'.join(res)+'\n'); print(len(res),'releases, all sums right')
