"""Ice painted by place in the room: every texel of a water texture knows its spot in the world, so cracks, frost and
snow run across the lake and no two tiles are alike."""
import numpy as np
from drift import vnoise
def cells(x,z,s,seed):
    """distance to the nearest border of a jittered cell pattern (crack lines), in world units"""
    a,b=x/s,z/s; i0,j0=np.floor(a),np.floor(b); best=np.full(x.shape,1e9); sec=best.copy(); bx=bz=np.zeros(x.shape); sx=sz=bx
    P=[]
    for di in (-1,0,1):
        for dj in (-1,0,1):
            i,j=i0+di,j0+dj; px=i+.15+.7*vnoise(i+.0,j+.0,1.,seed); pz=j+.15+.7*vnoise(i+.0,j+.0,1.,seed+1); d=(px-a)**2+(pz-b)**2
            P.append((d,px,pz))
    D=np.stack([p[0] for p in P]); o=np.argsort(D,0); X=np.stack([p[1] for p in P]); Z=np.stack([p[2] for p in P]); t=lambda A,k: np.take_along_axis(A,o[k:k+1],0)[0]
    x1,z1,x2,z2=t(X,0),t(Z,0),t(X,1),t(Z,1); L=np.hypot(x2-x1,z2-z1)+1e-6
    return ((x1+x2)/2-a)*(x2-x1)/L*s+((z1+z2)/2-b)*(z2-z1)/L*s
def place(faces,h,w):
    """texel -> world x, z of a texture, from the corners of the faces that show it"""
    uv=[];xz=[]
    for f in faces:
        for q,p in zip(f['uv'],f['xyz']): uv.append((q[0]&63,q[1]&63,1)); xz.append((p[0],p[2]))
    A,_,rk,_=np.linalg.lstsq(np.array(uv,float),np.array(xz,float),rcond=None)
    v,u=np.mgrid[0:h,0:w]; return A[0,0]*u+A[1,0]*v+A[2,0],A[0,1]*u+A[1,1]*v+A[2,1],rk
def ice(rgb,faces):
    h,w=rgb.shape[:2]; X,Z,rk=place(faces,h,w)
    if rk<3: X,Z=np.meshgrid(np.arange(w)*16.,np.arange(h)*32.)
    r,g,b=(rgb[...,i] for i in range(3)); L=rgb@np.array([.3,.59,.11])
    s=lambda a,c,x:(lambda t:t*t*(3-2*t))(np.clip((x-a)/(c-a),0,1))
    wx=X+500*(vnoise(X,Z,900,11)-.5); wz=Z+500*(vnoise(X,Z,900,12)-.5)
    deep=.6*vnoise(wx,wz,2600,13)+.4*vnoise(wx,wz,900,14); fine=.5*vnoise(X,Z,90,15)+.5*vnoise(X,Z,40,16)
    c=np.array([74,112,142.])*(1-s(.25,.75,deep))[...,None]+np.array([150,184,206.])*s(.25,.75,deep)[...,None]
    c=c*(.90+.20*fine)[...,None]
    c=c+38*(s(.62,.80,vnoise(X*.35+Z*.2,Z,240,17)))[...,None]                       # streaks swept clear and polished
    crack=np.maximum(1-cells(wx,wz,2300,21)/34,0)*s(.30,.55,vnoise(X,Z,1700,23)); hair=.55*np.maximum(1-cells(wx,wz,800,31)/20,0)*s(.45,.7,vnoise(X,Z,1300,24))
    k=np.clip(np.maximum(crack,hair)*1.2,0,1)[...,None]; c=c*(1-k)+np.array([232,244,252.])*k
    dust=s(.56,.74,.65*vnoise(wx,wz,1900,41)+.35*vnoise(X,Z,300,42)+.10*(fine-.5))[...,None]*.85; c=c*(1-dust)+np.array([226,234,244.])*(.92+.16*fine)[...,None]*dust
    water=s(-6,22,b-np.maximum(r,g*.93)+np.where(b>120,20,0))[...,None]                          # painted shore: earth and moss under snow
    shore=(rgb*.35+L[...,None]*.25)+np.array([120,128,140.])*(.55+.5*fine)[...,None]
    return c*water+shore*(1-water)
