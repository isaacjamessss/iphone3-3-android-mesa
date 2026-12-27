import sys
from PIL import Image,ImageChops
p=sys.argv[1]; W,H=320,480; N=W*H*4
bad=0
for a in '01':
    x=open(p+'/o%s.bin'%a,'rb').read(); y=open(p+'/n%s.bin'%a,'rb').read(); im=lambda d,i:Image.frombuffer('RGBA',(W,H),d[i*N:(i+1)*N],'raw','RGBA',0,1)
    print('alpha target',a,'frames',len(x)//N,len(y)//N)
    for f in range(5):
        out=[];worst=0
        for k in range(6):
            r=[]
            for b in range(3):
                i=(f*6+k)*3+b; d=ImageChops.difference(im(x,i),im(y,i)); m=max(e[1] for e in d.getextrema()); r.append(m)
                over=sum(sum(ch.histogram()[2:]) for ch in d.split()); worst=max(worst,100*over/N)
                if m>2: bad+=1
            out.append(r)
        print('  %-5s max diff [colour set][blend off/alpha/premult] %s  worst share off by >1: %.2f%%'%(['rgba','rgb','565','4444','la'][f],out,worst))
print('frames off by more than 2:',bad)
o=Image.new('RGB',(4*330,480),'red')
for j,(k,b) in enumerate(((1,1),(3,2))):
    for q,d in enumerate(('o0','n0')): o.paste(im(open(p+'/%s.bin'%d,'rb').read(),k*3+b).convert('RGB'),((j*2+q)*330,0))
o.save(p+'/m8.png')
