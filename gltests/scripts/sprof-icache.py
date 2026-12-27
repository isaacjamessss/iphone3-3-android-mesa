import sys,collections,os
d,files=sys.argv[1],sys.argv[2:]
maps=collections.defaultdict(list);pid=None
for l in open(d+'/maps',errors='replace'):
    if l.startswith('=='): pid=l.split()[1]
    else:
        p=l.split();a,b=p[0].split('-');maps[pid].append((int(a,16),int(b,16),int(p[2],16),p[-1].split('/')[-1]))
H=collections.defaultdict(lambda:[0]*16); lines=collections.defaultdict(collections.Counter)
for f in files:
    for l in open(d+'/'+f):
        p=l.split()
        if len(p)!=3: continue
        ip=int(p[2],16)
        if ip>=0xbf000000: n='kernel' if p[0]!='0' else None
        else: n=next((s for a,b,o,s in maps.get(p[0],[]) if a<=ip<b),None)
        if n: H[n][ip%64//4]+=1; lines[n][ip>>6]+=1
print('share of samples on the first instruction of a 64-byte line (6.2% if spread evenly)')
for n,h in sorted(H.items(),key=lambda x:-sum(x[1]))[:9]:
    t=sum(h); print('%5d %-46s first %4.1f%%  first two %4.1f%%  distinct lines %d (%.0f KB)'%(t,n[:46],100*h[0]/t,100*(h[0]+h[1])/t,len(lines[n]),len(lines[n])/16))
