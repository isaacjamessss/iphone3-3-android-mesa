import sys,subprocess,collections,bisect,re,os
sp=sys.argv[1]; samp=sys.argv[2]; lib=sys.argv[3]; d=os.path.dirname(samp); N=os.path.expanduser('~/Android/android-ndk-r23c/toolchains/llvm/prebuilt/linux-x86_64/bin/')
seg=[]
for l in subprocess.run([N+'llvm-readelf','-lW',lib],capture_output=True,text=True).stdout.splitlines():
    p=l.split()
    if p and p[0]=='LOAD': seg.append((int(p[1],16),int(p[2],16),int(p[4],16)))
syms=[]
for l in subprocess.run([N+'llvm-nm','-C','--defined-only',lib],capture_output=True,text=True).stdout.splitlines():
    p=l.split(None,2)
    if len(p)==3 and p[1] in 'tTwW' and not p[2].startswith('$'): syms.append((int(p[0],16)&~1,p[2]))
syms.sort(); k=[s[0] for s in syms]
maps=collections.defaultdict(list); pid=None; nm={}
for l in open(d+'/maps',errors='replace'):
    if l.startswith('=='): _,pid,n=l.split(None,2); nm[pid]=n.strip('\0\n ')
    else:
        p=l.split(); a,b=p[0].split('-'); maps[pid].append((int(a,16),int(b,16),int(p[2],16),p[-1].split('/')[-1]))
c=collections.defaultdict(collections.Counter); tot=0; hot=collections.defaultdict(collections.Counter)
for l in open(samp):
    p=l.split()
    if len(p)!=3: continue
    tot+=1; ip=int(p[2],16)
    if ip>=0xbf000000: continue
    for a,b,o,s in maps.get(p[0],[]):
        if a<=ip<b:
            off=ip-a+o; name=s
            if 'gallium' in s:
                for fo,va,sz in seg:
                    if fo<=off<fo+sz:
                        v=off-fo+va; i=bisect.bisect_right(k,v)-1; name=syms[i][1]; hot[name][v&~3]+=1
                c[nm[p[0]],'mesa'][name]+=1
            else: c[nm[p[0]],s][hex(off)]+=1
            break
for key in c:
    if key[1]=='mesa':
        t=sum(c[key].values()); print('##',key[0],'mesa samples',t,'= %.1f%% of CPU'%(100*t/tot))
        for n,v in c[key].most_common(int(sys.argv[4]) if len(sys.argv)>4 else 45): print('  %5.1f%% %4d %s'%(100*v/t,v,n))
if len(sys.argv)>5:
    for n in sys.argv[5].split(','):
        print('hot',n,[(hex(a),x) for a,x in hot[n].most_common(14)])
