import bisect,collections,re,sys
ks=[]
for l in open('kallsyms',errors='replace'):
    p=l.split()
    if len(p)>=3 and p[1] in 'tTwW' and not p[2].startswith('$'):
        ks.append((int(p[0],16),p[2]))
ks.sort(); ka=[k[0] for k in ks]
maps=collections.defaultdict(list); pid=None; names={}
for l in open('maps',errors='replace'):
    if l.startswith('=='): _,pid,n=l.split(None,2); names[pid]=n.strip('\0\n '); continue
    p=l.split(); a,b=p[0].split('-'); maps[pid].append((int(a,16),int(b,16),int(p[2],16),p[-1]))
for l in open('ps',errors='replace'):
    p=l.split(None,4)
    if p and p[0].isdigit(): names.setdefault(p[0],p[-1].strip()[:40])
tot=0; bp=collections.Counter(); kf=collections.Counter(); kp=collections.Counter(); ul=collections.Counter(); thr=collections.Counter()
for l in open('sprof.txt'):
    p=l.split()
    if len(p)!=3: continue
    pid,tid,ip=p[0],p[1],int(p[2],16); tot+=1; n=names.get(pid,pid)
    k=ip>=0xbf000000
    bp[(n,'K' if k else 'U')]+=1; thr[(n,tid)]+=1
    if k:
        f=ks[max(0,bisect.bisect_right(ka,ip)-1)][1]; 
        if pid!='0': kf[f]+=1; kp[(n,f)]+=1
    else:
        for a,b,o,s in maps.get(pid,[]):
            if a<=ip<b: ul[(n,s.split('/')[-1])]+=1; break
        else: ul[(n,'?')]+=1
print('samples',tot)
for t,c in (('proc',bp),('thread',thr),('kernel fn (all but idle)',kf),('user lib',ul),('kernel by proc',kp)):
    print('--',t)
    for k,v in c.most_common(26): print('%5.1f%% %s'%(100*v/tot,k))
