"""cadeia de chamadas estática no eboot: quem.py <endereço> [níveis]. Início de função pelo exidx; chamadores por
bl/blx imediato; marca o índice no .init_array e o main."""
import sys, struct, bisect
import vitarecomp.module as mm
m = mm.load(open('../sfxt-dump/elf/eboot.elf','rb').read(),'e')
s=m.segments[0]; code=bytes(s.data[:s.filesz]); base=s.vaddr
f=struct.unpack_from("<15I", bytes(m.read(m.info_addr,0x5C)), 0x20)
a,end=base+f[11],base+f[12]; starts=[]
while a<end:
    w=struct.unpack_from('<I',bytes(m.read(a,4)))[0]&0x7FFFFFFF
    if w&0x40000000: w-=0x80000000
    starts.append((a+w)&0xFFFFFFFE); a+=8
starts.sort()
ia={(struct.unpack_from('<I', bytes(m.read(x,4)))[0]&~1):i for i,x in enumerate(range(0x81d36a2c,0x81d37988,4))}
calls={}
for off in range(0,len(code)-4,2):
    h1,h2=struct.unpack_from('<HH',code,off)
    if (h1&0xF800)==0xF000 and (h2&0xD000) in (0xD000,0xC000):
        S=(h1>>10)&1; J1=(h2>>13)&1; J2=(h2>>11)&1
        imm=(S<<24)|((1-(J1^S))<<23)|((1-(J2^S))<<22)|((h1&0x3FF)<<12)|((h2&0x7FF)<<1)
        if S: imm-=1<<25
        pc=base+off+4; t=pc+imm if (h2&0xD000)==0xD000 else (pc&~3)+imm
        calls.setdefault(t&0xFFFFFFFF,[]).append(base+off)
def fn(x): return starts[bisect.bisect_right(starts,x)-1]
def tag(x): return (f" [init_array #{ia[x]}]" if x in ia else "")+(" [main]" if x==0x816f7718 else "")
x=int(sys.argv[1],16); lv=int(sys.argv[2]) if len(sys.argv)>2 else 6
seen=set()
def up(x,d):
    f0=fn(x); print("  "*d+f"{hex(x)} em {hex(f0)}{tag(f0)}")
    if d>=lv or f0 in seen: return
    seen.add(f0)
    for c in calls.get(f0,[])[:4]: up(c,d+1)
up(x,0)
