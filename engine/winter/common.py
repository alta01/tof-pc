import json,sys,os,struct
from pathlib import Path
HERE=Path(__file__).resolve().parent; sys.path.insert(0,str(HERE.parent))
from tof.formats import stage as S
from tof.formats.character_tex import lz_decode
from tools.scene.stagethumbs import face_normal_up
from tools import override
DUPS=json.loads((HERE/'dups.json').read_text())
def files(i): return [override.read_original(os.environ['TOF_DISC'],d[0]) for d in DUPS[str(i)]]
def tex_rows(pack,k):
    """(w,h, rows of 15-bit words, rows of palette indices)"""
    r=pack['records'][k]; px,py,pw,ph=r['rect']; n=2 if r['depth']==8 else 4; v=pack['vram']; cx,cy=r['clut'][:2]
    pal=struct.unpack_from('<%dH'%(256 if n==2 else 16),v,2*(cy*1024+cx)); idx=[]
    for y in range(ph):
        row=[]
        for x in range(pw):
            hw=struct.unpack_from('<H',v,2*((py+y)*1024+px+x))[0]
            row+=[(hw>>(8*i))&255 for i in range(2)] if n==2 else [(hw>>(4*i))&15 for i in range(4)]
        idx.append(row)
    return pw*n,ph,pal,idx
def upness(t):
    n=face_normal_up(t); L=sum(c*c for c in n)**.5
    return (n[1]/L if L else 0, L/2)
def stats(m):
    d={}
    for t in S.triangles(m):
        f=t[6]
        if 'tex' not in f: continue
        u,a=upness(t); e=d.setdefault(f['tex'],[0,0,0,0,[0,0,0],0])
        e[0]+=1; e[1]+=a; e[2]+=a*u; e[3]+=a*(u>.6)
        for c in t[3:6]:
            for k in range(3): e[4][k]+=c[k]
            e[5]+=1
    return d
