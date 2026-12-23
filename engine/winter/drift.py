"""Snow that lies where the room puts it: a second, additive layer over the ground whose amount is set per corner from
the corner's place in the world, so drifts run across tile edges. No tile carries a drift of its own."""
import numpy as np
from common import *
from tof.formats.character import attr_size
SEMI4,SEMI3=0x3c,0x34        # type bit 0x10: see-through (800261dc)
def vnoise(x,z,s,seed):
    """smooth value noise at world scale s"""
    def h(i,j):
        v=(i.astype(np.int64)*374761393+j.astype(np.int64)*668265263+seed*974711)&0xffffffff; v=((v^(v>>13))*1274126177)&0xffffffff
        return ((v^(v>>16))&0xffff)/65535.
    a,b=x/s,z/s; i,j=np.floor(a),np.floor(b); f,g=a-i,b-j; f=f*f*(3-2*f); g=g*g*(3-2*g)
    return (h(i,j)*(1-f)+h(i+1,j)*f)*(1-g)+(h(i,j+1)*(1-f)+h(i+1,j+1)*f)*g
def field(m,cfg,dirt):
    """{(x,y,z): snow 0..1} for every corner of an up-facing face"""
    P={}; tri=[]
    for t in S.triangles(m):
        q=np.array(t[:3],float); u,a=upness(t); tri.append(q)
        f=t[6]
        if u>.45 and 'tex' in f:
            for p in t[:3]: e=P.setdefault(tuple(p),[0,0]); e[0]+=1; e[1]+=f['tex'] in dirt
    key=list(P); V=np.array(key,float); T=np.array(tri); A=T[:,0]; E1=T[:,1]-A; E2=T[:,2]-A
    # open sky: rays from just above each corner. wind blows along +x, a little +z: its rays count apart
    def hit(D,far):
        D=np.array(D,float); D/=np.linalg.norm(D); O=V+np.array([0,-40,0]); pv=np.cross(D,E2); det=(E1*pv).sum(1); ok=abs(det)>1e-6; inv=np.where(ok,1/np.where(ok,det,1),0)
        r=np.zeros(len(V))
        for s in range(0,len(V),256):
            tv=O[s:s+256,None]-A[None]; uu=(tv*pv).sum(2)*inv; qv=np.cross(tv,E1[None]); vv=(qv@D)*inv; tt=(qv*E2).sum(2)*inv
            h=(uu>=0)&(vv>=0)&(uu+vv<=1)&(tt>1)&(tt<far)&ok; r[s:s+256]=h.any(1)
        return r
    sky=1-np.mean([hit(d,9000) for d in [(0,-1,0)]+[(np.cos(a)*r,-1,np.sin(a)*r) for r in (.5,1.2) for a in np.arange(6)*np.pi/3]],0)
    lee=np.mean([hit(d,700) for d in ((1,-.12,.2),(1,-.12,-.4),(.9,-.12,.9))],0)       # a wall just downwind: snow piles up against it
    bare=np.mean([hit(d,900) for d in ((-1,-.12,-.2),(-1,-.12,.4))],0)                 # a wall just upwind: swept
    x,z=V[:,0],V[:,2]; wx=x+900*(vnoise(x,z,2600,5)-.5); wz=z+900*(vnoise(x,z,2600,6)-.5)
    n=.55*vnoise(wx,wz,3300,1)+.30*vnoise(wx,wz,1500,2)+.15*vnoise(wx,wz,640,3); r=(n-n.mean())/(n.std()+1e-6)
    path=np.array([P[k][1]/P[k][0] for k in key])
    s=cfg.get('snow',.5)+cfg.get('vary',.30)*r+.30*(sky-np.median(sky))+.35*lee-.12*bare-cfg.get('trod',.30)*path
    return dict(zip(key,np.clip(s,0,1)))
def place(p,s):
    """tile corners from the world place; a face lies in one s-cell, and the tile wraps, so neighbours meet"""
    o=[s*np.floor((min(q[k] for q in p)+8)/s) for k in (0,2)]; z=max(s,*(max(q[k] for q in p)-o[j] for j,k in enumerate((0,2))))
    return [tuple(int(min(63,max(0,round(64*(q[k]-o[j])/z)))) for j,k in enumerate((0,2))) for q in p]
def add(mod,cfg,tile,skip,dirt,stone):
    m=S.parse(bytes(mod)); F=field(m,cfg,dirt); h=S.HEADER.unpack_from(mod,0); ins=[]; own={}; n=0; s=cfg.get('scale',2048)
    for k,me in enumerate(m['meshes']):
        if me['bare'] or any(t&7==2 for _,_,t in me['groups']): continue
        G={SEMI4:[],SEMI3:[]}
        for f in me['faces']:
            if 'tex' not in f or f['tex'] in skip or f['type']&0x40: continue
            p=f['xyz']; u,_=upness(p[:3])
            if u<=.45: continue
            amt=[min(1,F.get(tuple(q),0)+(.35 if f['tex'] in stone else 0))*min(1,(u-.35)/.35) for q in p]
            if max(amt)<.04: continue
            G[SEMI4 if len(p)==4 else SEMI3].append((f['idx'],amt,place(p,s),p))
        gb=fb=ab=b''
        for t,fs in G.items():
            if not fs: continue
            gb+=struct.pack('<HBB',len(fs),0x77,t); n+=len(fs)
            for idx,amt,uv,p in fs:
                fb+=struct.pack('<4H',*(tuple(idx)+(idx[-1],))[:4])
                for a in amt: c=cfg.get('light',112)*(a*a*(3-2*a)*.6+a*.4); ab+=bytes(int(min(255,c*q)) for q in (.94,1.0,1.08))
                ab+=bytes([tile])+b''.join(bytes(q) for q in uv)
        if not gb: continue
        d=list(S.MESH.unpack_from(mod,h[11]+48*k)); pad=-len(ab)%4
        d[1]+=sum(map(len,G.values())); d[3]+=len(gb)//4; S.MESH.pack_into(mod,h[11]+48*k,*d)
        ins+=[(d[4],gb),(d[5],fb),(d[7],b'\0'*pad+ab)]; own[k]=(len(gb),len(fb),len(ab))
    from ice import insert
    out=insert(bytes(mod),ins); om=S.HEADER.unpack_from(out,0)[11]
    for k,(g,f,a) in own.items():        # the new faces come first in their mesh: same depth, drawn after (on top)
        d=list(S.MESH.unpack_from(out,om+48*k)); d[4]-=g; d[5]-=f; d[7]-=a; S.MESH.pack_into(out,om+48*k,*d)
    chk=S.parse(bytes(out)); v=np.array(list(F.values()))
    print('  drift faces',n,'bytes +%d'%(len(out)-len(mod)),chk['notes'],'snow p10/50/90',np.percentile(v,[10,50,90]).round(2)); return out
