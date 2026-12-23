"""Real icicles and a meltwater texture for the descent (stage 441), by inserting vertices/faces into the model."""
import random
import numpy as np
from common import *
from tof.formats.character import attr_size
TRI=0x21; STREAM=57; SAME=56
def insert(raw,ins):
    """ins [(pos,bytes)], lengths multiples of 4; every stored offset at or after pos moves with its block"""
    ins=sorted((p,b) for p,b in ins if b); assert all(len(b)%4==0 for _,b in ins)
    out=bytearray(); at=0
    for p,b in ins: out+=raw[at:p]+b; at=p
    out+=raw[at:]
    mv=lambda o: o+sum(len(b) for p,b in ins if p<=o) if 0<o<len(raw) else o
    h=list(S.HEADER.unpack_from(raw,0)); nm=h[5]; om=h[11]; walk=h[12]
    for k in (10,11,12): h[k]=mv(h[k])
    h[10]=S.HEADER.unpack_from(raw,0)[10]                      # pool start stays; it grows at its end
    S.HEADER.pack_into(out,0,*h)
    for k in range(nm):
        d=list(S.MESH.unpack_from(raw,om+48*k)); d[4:8]=[mv(x) for x in d[4:8]]; d[8:10]=[mv(x) for x in d[8:10]]
        S.MESH.pack_into(out,h[11]+48*k,*d)
    poly=struct.unpack_from('<I',raw,walk+4)[0]; struct.pack_into('<I',out,h[12]+4,mv(poly)); return out
def walls(m):
    """wall quads with a flat top edge: (mesh, face, topL, topR, botL, botR, normal)"""
    r=[]
    for mi_,me in enumerate(m['meshes']):
        if me['bare']: continue
        for fi,f in enumerate(me['faces']):
            if f['type']!=0x2c or 'tex' not in f: continue
            p=f['xyz']; u,a=upness(p[:3])
            if abs(u)>.3: continue
            o=sorted(range(4),key=lambda k:p[k][1])
            if abs(p[o[0]][1]-p[o[1]][1])>40 or p[o[2]][1]-p[o[1]][1]<200: continue
            n=face_normal_up(p[:3]); L=(n[0]**2+n[2]**2)**.5 or 1; n=(n[0]/L,n[2]/L)
            r.append((mi_,fi,o,p,n))
    return r
def add_ice(mod,rng=random.Random(5),want=120,streams=7):
    m=S.parse(bytes(mod)); W=walls(m); floor=set()
    for t in S.triangles(m):
        if upness(t)[0]>.6:
            for p in t[:3]: floor.add(tuple(p))
    lips=[w for w in W if tuple(w[3][w[2][0]]) in floor and tuple(w[3][w[2][1]]) in floor]
    print('  walls',len(W),'lips',len(lips))
    # ---- streams: whole wall quads, from a lip down
    bytop={}
    for w in W: bytop.setdefault(frozenset((tuple(w[3][w[2][0]]),tuple(w[3][w[2][1]]))),w)
    chains=[]
    for w in lips:
        c=[w]
        while len(c)<8:
            q=c[-1]; b=bytop.get(frozenset((tuple(q[3][q[2][2]]),tuple(q[3][q[2][3]]))))
            if not b or b in c: break
            c.append(b)
        chains.append(c)
    chains.sort(key=lambda c:-sum(q[3][q[2][3]][1]-q[3][q[2][0]][1] for q in c)); used=[]; ys=[]
    def near(c): p=c[0][3]; q=c[0][2]; x,y,z=[(p[q[0]][k]+p[q[1]][k])/2 for k in range(3)]; return y<-25000 and abs(x-2560)<4200 and abs(z-300)<4200
    if streams: used=[c for c in chains if near(c)][:3]; ys=[c[0][3][c[0][2][0]][1] for c in used]; print('  first ledge',[c[0][3] for c in used]); streams+=len(used)
    for c in (chains if streams else []):
        y=c[0][3][c[0][2][0]][1]
        if all(abs(y-z)>2600 for z in ys): used.append(c); ys.append(y)
        if len(used)==streams: break
    wet=set()
    for c in used:
        for mi_,fi,o,p,n in c:
            me=m['meshes'][mi_]; at=me['span']['attrs']+sum(attr_size(f['type']) for f in me['faces'][:fi]); wet.add((mi_,fi))
            r=(-n[1],n[0]); mid=sum(p[k][0]*r[0]+p[k][2]*r[1] for k in range(4))/4
            mod[at+12]=STREAM
            for k in range(4):
                mod[at+3*k:at+3*k+3]=bytes((122,128,136)); mod[at+13+2*k]=63 if p[k][0]*r[0]+p[k][2]*r[1]>mid else 0
                mod[at+14+2*k]=63 if k in o[2:] else 0
    print('  streams at y',ys,'quads',len(wet))
    # ---- icicles
    per={}; spots=[]
    for w in lips:
        if (w[0],w[1]) in wet: pass
        a,b=w[3][w[2][0]],w[3][w[2][1]]; L=((a[0]-b[0])**2+(a[2]-b[2])**2)**.5; drop=min(w[3][w[2][2]][1],w[3][w[2][3]][1])-max(a[1],b[1])
        for _ in range(max(1,int(L/230))): spots.append((w,rng.random()*.94+.03,drop))
    rng.shuffle(spots); spots=spots[:want]; pools={}; h=S.HEADER.unpack_from(mod,0)
    for w,t,drop in spots:
        pool,cnt=m['meshes'][w[0]]['pool']; verts=pools.setdefault((pool,cnt),[])
        a,b=w[3][w[2][0]],w[3][w[2][1]]; n=w[4]; big=rng.random()**2; ln=min(150+330*big,drop*.8); rad=22+22*big
        c=[a[k]+(b[k]-a[k])*t for k in range(3)]; tx,tz=-n[1],n[0]; i0=cnt+len(verts)
        def V(s,o,d): return tuple(int(round(v)) for v in (c[0]+tx*s+n[0]*o,c[1]+d,c[2]+tz*s+n[1]*o))
        verts+=[V(-rad,4,-6),V(rad,4,-6),V(0,4+rad*1.5,-6),V(rng.uniform(-6,6),8+rad*.4,ln)]
        hi,mid,tip=(150,172,196),(96,126,160),(190,214,232)
        # faces wound to be seen from outside: checked against the normal
        for x,y,ca,cb in ((i0,i0+2,mid,hi),(i0+2,i0+1,hi,mid)):
            q=[verts[k-cnt] for k in (x,y,i0+3)]; nn=face_normal_up(q); side=nn[0]*n[0]+nn[2]*n[1]
            f=(x,y,i0+3) if side>0 else (y,x,i0+3); col=(ca,cb,tip) if side>0 else (cb,ca,tip)
            per.setdefault(w[0],[]).append((f,col))
    ins=[(pool+8*cnt,b''.join(struct.pack('<3hH',*v,0) for v in vs)) for (pool,cnt),vs in pools.items()]
    for k,fs in per.items():
        d=list(S.MESH.unpack_from(mod,h[11]+48*k)); sp=m['meshes'][k]['span']; at=b''.join(bytes(x) for _,c in fs for x in c)
        ins+=[(d[4]+4*d[3],struct.pack('<HBB',len(fs),0x77,TRI)),(d[5]+8*d[1],b''.join(struct.pack('<4H',*f,f[2]) for f,_ in fs)),(sp['attrs_end'],None)]
        # attributes are unaligned: add them right after the last face's, and pad the insertion to 4
        ins[-1]=(sp['attrs_end'],at+b'\0'*(-len(at)%4))
        d[1]+=len(fs); d[3]+=1; d[2]+=4*len(fs)//2; S.MESH.pack_into(mod,h[11]+48*k,*d)
    out=insert(bytes(mod),ins); chk=S.parse(bytes(out)); print('  icicles',len(spots),'bytes +%d'%(len(out)-len(mod)),chk['notes']); return out
def stream_tex(rock):
    """rock: 64,64,3 -> (palette words, index 64x64). Indices 10..15 cycle (native/weather.c turns them)."""
    y,x=np.mgrid[0:64,0:64]; rng=np.random.default_rng(3); off=np.repeat(rng.integers(0,64,16),4)[:64]
    c=32+3*np.sin(2*np.pi*y/64); half=17+3*np.sin(4*np.pi*y/64+1); inside=np.abs(x-c)<half; lip=(np.abs(x-c)<half+4)&~inside
    flow=((y+off[x]+2*np.sin(x*.8))%32/32*6).astype(int)%6
    g=rock@np.array([.3,.59,.11]); lv=np.clip((g/ max(g.max(),1)*8).astype(int),0,7); idx=np.where(inside,10+flow,np.where(lip,8+((x+y)%3==0),lv))
    col=[tuple(18+v*k/7 for v,k in zip((80,88,104),(j,)*3)) for j in range(8)]+[(150,176,204),(206,224,240)]+[(58,96,140),(74,116,162),(104,148,190),(170,206,232),(120,162,200),(82,124,170)]
    return [int(r*31/255)|int(g_*31/255)<<5|int(b*31/255)<<10 for r,g_,b in col],idx
if __name__=='__main__':
    raw=S.decode(files(441)[1]); m=S.parse(raw); lips=[w for w in walls(m)]
    import json as J
    seen=[(w[3][w[2][0]],w[3][w[2][1]],w[4]) for w in lips]
    for y in (-6451,-3072,-15872,-24576,-20480,-11264): print(y,[ (tuple(a),tuple(b),(round(n[0],1),round(n[1],1))) for a,b,n in seen if a[1]==y][:3])
