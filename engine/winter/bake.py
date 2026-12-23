"""bake.py STAGE...  -> out/winter/recipes/<stage>.tofovr   (prototype)"""
import sys,struct,math
import numpy as np
from common import *
from tof.formats.character import attr_size
from tools import override
from tools.model.bundle import lz_encode
import ice,drift,lake
# cover: snow on moss/grass; path: powder on dirt; cap: up-facing bare faces; gain: light on snow; glow: backdrop light
CFG={
 249:dict(snow=.42,trod=.30,cover=.60,path=.30,gain=1.45,tile=14,cap=(58,12),dirt=(55,10,12,60),bark=(1,2,5),sky=61,ice=range(26,51),name='entrance'),
 225:dict(snow=.40,trod=.30,cover=.60,path=.30,gain=1.45,tile=4,cap=(39,38),dirt=(18,19,30),bark=(1,2,3),sky=113,ice=range(47,107),name='stumps'),
 223:dict(snow=.46,light=72,cover=.86,path=.62,gain=1.65,tile=1,cap=(51,1),dirt=(44,48),bark=(58,59,60),sky=96,soft=(57,),name='clearing'),
 210:dict(snow=.42,trod=.30,cover=.64,path=.34,gain=1.45,tile=4,cap=(26,27),dirt=(21,32,34),bark=(0,1,2),sky=116,ice=range(48,116),name='shallows'),
 261:dict(snow=.72,vary=.26,light=62,cover=1.3,path=1.0,gain=2.3,tile=2,cap=(38,2),dirt=(),top=200,day=63,grey=1,specks=.42,name='peak'),
 441:dict(cover=.9,path=0,gain=1.0,frost=.30,name='descent'),
 217:dict(snow=.45,light=88,cover=.74,path=.45,gain=1.5,tile=7,cap=(32,31),dirt=(35,40,44),bark=(1,2,3),sky=85,ice=range(9,18),name='statue'),
 252:dict(cover=.9,path=0,gain=1.0,frost=.34,ice_stone=1,icicles=90,keep=(62,63),name='green cave'),
 271:dict(cover=.9,path=0,gain=1.0,frost=.34,ice_stone=1,icicles=24,name='cave pool'),
 280:dict(snow=.55,light=105,cover=.8,path=.45,gain=1.6,tile=2,cap=(11,7),dirt=(),bark=(28,29,30),top=170,name='stump jumps'),
 517:dict(snow=.50,light=62,cover=.92,path=.70,gain=1.12,tile=93,cap=(37,37),dirt=(104,107,101),name='tower'),
}
SNOW_HI=np.array([246,250,255.]); SNOW_LO=np.array([150,172,212.])
def smooth(a,b,x): t=np.clip((x-a)/(b-a),0,1); return t*t*(3-2*t)
def noise(n=64,seed=7,cells=(4,8,16,32),fall=.6):
    rng=np.random.default_rng(seed); out=np.zeros((n,n)); amp=1; tot=0
    for c in cells:
        g=rng.random((c,c)); u=np.arange(n)*c/n; i=u.astype(int); f=u-i; f=f*f*(3-2*f); j=(i+1)%c
        A=g[np.ix_(i,i)]; B=g[np.ix_(i,j)]; C=g[np.ix_(j,i)]; D=g[np.ix_(j,j)]
        fx=f[None,:]; fy=f[:,None]; out+=amp*((A*(1-fx)+B*fx)*(1-fy)+(C*(1-fx)+D*fx)*fy); tot+=amp; amp*=fall
    out/=tot; r=out.ravel().argsort().argsort().reshape(n,n)/(n*n-1); return r   # uniform ranks
N=noise(); FINE=noise(seed=21); CLUMP=noise(seed=33,cells=(9,17,32),fall=.75)
def blur(a,k=4):
    p=np.pad(a,k,mode='wrap'); c=np.cumsum(np.cumsum(p,0),1); c=np.pad(c,((1,0),(1,0))); s=2*k+1
    return (c[s:,s:]-c[:-s,s:]-c[s:,:-s]+c[:-s,:-s])/(s*s)
def lum(a): return a@np.array([.3,.59,.11])
def i_peak(c): return c['name']=='peak'
def snowed(rgb,cfg,k,up):
    """rgb float h,w,3 -> (new rgb, is-snowy fraction)"""
    h,w=rgb.shape[:2]; n=np.tile(N,(h//64+1,w//64+1))[:h,:w]; f=np.tile(FINE,(h//64+1,w//64+1))[:h,:w]
    if 'snow' in cfg and up>.3: n=np.tile(CLUMP,(h//64+1,w//64+1))[:h,:w]      # no big blotch may belong to a tile
    r,g,b=(rgb[...,i] for i in range(3)); L=lum(rgb); Lb=blur(L,3)
    if k in cfg.get('keep',()): return rgb,0
    if k==cfg.get('sky'):       # canopy glow: yellow-green light -> pale winter light, trunks cool
        glow=smooth(60,190,L)[...,None]; cold=L[...,None]*np.array([.80,.95,1.22])
        out=rgb*.45*np.array([.8,.95,1.2])+cold*.45; out=out*(1-glow)+(np.array([196,214,238.])*(.45+.55*glow))*glow
        ground=smooth(.72,.80,np.arange(h)/h)[:,None]*smooth(8,30,L)
        out=out*(1-.7*ground[...,None])+np.array([150,168,200.])*.7*ground[...,None]; return out,0
    if k==cfg.get('day'):       # open sky: overcast
        return np.array([176,190,208.])+(L[...,None]-L.mean())*np.array([.42,.40,.36]),0
    if k in cfg.get('ice',()) :   # green pool -> skin of ice, with its swirls
        t=np.clip(L/150,0,1)[...,None]; ice=np.array([38,74,104.])*(1-t)+np.array([214,240,255.])*t; grn=smooth(0,18,g-r)[...,None]
        return ice*grn+(rgb*.55+np.array([110,122,142.])*.45)*(1-grn),0
    if k in cfg.get('water',()):
        return rgb*np.array([.78,.95,1.0])+np.array([10,16,18.]),0
    green=smooth(1.02,1.22,g/np.maximum(r,1))*smooth(1.1,1.35,g/np.maximum(b,1))
    if i_peak(cfg) and k==1: green=np.ones_like(L)
    frac=float(green.mean())
    if 'frost' in cfg:          # caves: cool stone, frost on the high edges of floor tiles
        if 'ice_stone' in cfg: q=np.clip(L/150,0,1)[...,None]; rgb=np.array([16,30,50.])*(1-q)+np.array([150,196,232.])*q
        cool=rgb*np.array([.72,.86,1.10]); cool=cool*.75+lum(cool)[...,None]*np.array([.92,1.0,1.14])*.25
        w=smooth(.55,1,f*.5+L/np.percentile(L,97)*.5)*(cfg['frost']*(2.0 if up>.5 else .7))
        w=np.clip(w,0,.85)[...,None]; return cool*(1-w)+np.array([206,224,246.])*w,(1 if up>.5 else 0)
    shade=np.clip((Lb/max(np.median(Lb),1))*.62+.38,.18,1.06)          # painted shadows stay
    full=cfg.get('cap',(None,))[0]==k
    if full: green=np.ones_like(L); frac=1.; shade=np.ones_like(L)
    detail=np.clip((L-Lb)/30,-1,1)
    t=np.clip(.62+.38*detail+.35*(f-.5),0,1)[...,None]
    snow=(SNOW_LO*(1-t)+SNOW_HI*t)*shade[...,None]
    grey=L[...,None]*np.array([.92,1.0,1.10]); dim=(rgb*.60+grey*.40)*np.array([.86,.92,1.0])*.92
    # powder: drifts decide where, the leaf or grain under it decides how much
    depth=cfg['cover']-cfg.get('thin',.12 if 'snow' in cfg else 0)-(.62*n+.38*f)+.16*detail
    wg=.92*smooth(-.20,.16,depth)
    wd=.80*smooth(-.22,.16,cfg['path']-(.45*n+.55*f)+.10*detail)
    if up<.3 and frac<.03: wd=.45*smooth(-.05,.08,cfg.get("specks",.10)-f+.05*detail)       # bark, cliff: specks
    elif up<.3: wd=wd*.30; wg=wg*.75
    wt=np.clip(green*wg+(1-green)*wd,0,1)
    if full and 'snow' in cfg:            # the drift layer's own texture: soft clumps, no strong mark to recognise
        c=np.tile(CLUMP,(h//64+1,w//64+1))[:h,:w]; q=(.42+.58*smooth(.05,.95,c))[...,None]; return np.array([240,246,255.])*q,1.
    if full: wt=np.full_like(L,.97)
    return dim*(1-wt[...,None])+snow*wt[...,None],frac
def kmeans(px,k):
    """px n,3 -> centres k,3. Colours count by the square root of their area, so a small brown path keeps its brown."""
    q=(np.clip(px,0,255)/255*31).round().astype(int); key=q[:,0]|q[:,1]<<5|q[:,2]<<10; u,c=np.unique(key,return_counts=True)
    P=np.stack([u&31,u>>5&31,u>>10&31],-1)*255/31.; w=np.sqrt(c); W3=np.array([.55,.77,.34])
    if len(u)<=k: return P
    A=P*W3; C=[A[np.argmax(w)]]; d=((A-C[0])**2).sum(1)
    for _ in range(k-1):
        j=np.argmax(d*w); C.append(A[j]); d=np.minimum(d,((A-A[j])**2).sum(1))
    C=np.array(C)
    for _ in range(12):
        a=((A[:,None]-C[None])**2).sum(2).argmin(1)
        for j in range(k):
            s=a==j
            if s.any(): C[j]=np.average(A[s],axis=0,weights=w[s])
    return C/W3
def encode(new,old,pal,ncol):
    """quantize -> (palette words, index rows); word 0 stays transparent"""
    h,w=old.shape; words=np.array(pal)[old]; clear=words==0; stp=np.mean((words[~clear]&0x8000)!=0)>.5 if (~clear).any() else False
    room=ncol-(1 if clear.any() else 0); on=~clear.reshape(-1); px=new.reshape(-1,3)[on]; p=kmeans(px,room); W3=np.array([.55,.77,.34])
    qi=np.concatenate([(((x[:,None]-p[None])*W3)**2).sum(2).argmin(1) for x in np.array_split(px,max(1,len(px)//4096))])
    idx=np.zeros(h*w,int); idx[on]=qi+(1 if clear.any() else 0); idx=idx.reshape(h,w)
    c=np.clip(np.round(p*31/255),0,31).astype(int); v=c[:,0]|c[:,1]<<5|c[:,2]<<10; v=np.where(v==0,0x0421 if not stp else 0x8000,v)|(0x8000 if stp else 0)
    v=list(v); 
    if clear.any(): v=[0]+v
    return (v+[0]*ncol)[:ncol],idx
def tex_rgb(pack,k):
    W,Hh,pal,idx=tex_rows(pack,k); wd=np.array(pal)[np.array(idx)]; return np.stack([(wd&31),(wd>>5&31),(wd>>10&31)],-1)*255/31.
def bake(i):
    cfg=CFG[i]; a,b=files(i); lzp=struct.unpack_from('<I',a,0)[0]!=0
    raw=bytearray(lz_decode(a,0)[0]) if lzp else bytearray(a); pack=S.texture_pack(a); mod=bytearray(S.decode(b)); m=S.parse(bytes(mod)); st=stats(m)
    n=len(pack['records']); pos=8+24*n; snowy={}; groups={}; at_=[]
    for k,r in enumerate(pack['records']):
        cw,ch=r['clut'][2:]; pw,ph=r['rect'][2:]; at_.append((pos,pos+2*cw*ch)); pos+=2*cw*ch+2*pw*ph
        W,Hh,pal,idx=tex_rows(pack,k); old=np.array(idx); wd=np.array(pal)[old]
        rgb=np.stack([(wd&31),(wd>>5&31),(wd>>10&31)],-1)*255/31.; e=st.get(k); up=e[3]/max(e[1],1) if e else 0
        fr=[f for me in m['meshes'] if not me['bare'] for f in me['faces'] if f.get('tex')==k] if k in cfg.get('ice',()) else []
        new,snowy[k]=(lake.ice(rgb,fr),0) if fr else snowed(rgb,cfg,k,up); groups.setdefault(r['clut'],[]).append((k,new,old,pal))
    for clut,g in groups.items():
        ncol=256 if clut[2]>16 else 16
        # one palette for every texture that shares it: quantize them as one strip
        v,ix=encode(np.concatenate([x[1].reshape(1,-1,3) for x in g],1),np.concatenate([x[2].reshape(1,-1) for x in g],1),g[0][3],ncol)
        if 'snow' in cfg and any(x[0]==cfg['cap'][0] for x in g): v=[q|0x8000 if q else 0 for q in v]
        ix=ix[0]; o=0
        for k,new,old,_ in g:
            r=pack['records'][k]; pa,xa=at_[k]; flat=ix[o:o+old.size]; o+=old.size
            struct.pack_into('<%dH'%(clut[2]*clut[3]),raw,pa,*v[:clut[2]*clut[3]])
            by=(flat if r['depth']==8 else flat[0::2]|flat[1::2]<<4).astype('uint8').tobytes(); assert len(by)==2*r['rect'][2]*r['rect'][3]
            raw[xa:xa+len(by)]=by
    if i==441:
        v,ix=ice.stream_tex(tex_rgb(pack,5)); pa,xa=at_[57]; struct.pack_into('<16H',raw,pa,*v); f=ix.reshape(-1); raw[xa:xa+2048]=(f[0::2]|f[1::2]<<4).astype('uint8').tobytes()
    # model: retarget bare up-facing faces to the snow tile, and light the snow
    T=cfg.get('tile'); recs=pack['records']
    def org(k): r=recs[k]; mul=2 if r['depth']==8 else 4; return ((r['rect'][0]&63)*mul, r['rect'][1]&255, r['rect'][2]*mul, r['rect'][3])
    capped=0
    for me in m['meshes']:
        if me['bare']: continue
        at=me['span']['attrs']; 
        for f in me['faces']:
            t=f['type']; nn=4 if t&8 else 3; mode=t&7; size=attr_size(t) if mode!=2 else 0
            if mode==2: print('  mode2 face: rest of mesh skipped'); break
            nc=nn if mode in (1,4,5) else 1; p=f['xyz']; u,_=upness((p[0],p[1],p[2]))
            k=f.get('tex'); hot=False
            if i==441 and k==57: mod[at+3*nc]=56
            if k is not None and k<n:
                spec=k in cfg.get('ice',()) or k in cfg.get('water',())
                hot=snowy[k]>.08 and u>.35
                if T is not None and not spec:
                    c,sub=cfg['cap']; r=recs[k]; q=at+3*nc
                    if k==c: mod[q]=sub
                    elif 'snow' in cfg: hot=hot or (u>.55 and k not in cfg['dirt'])
                    elif u>(.34 if k in cfg.get('soft',()) else .55) and snowy[k]<=.08 and k not in cfg['dirt'] and (k not in cfg.get('bark',()) or (nn==4 and u>.8)) and r['rect'][3]<=64: mod[q]=c; hot=True; capped+=1
            for j in range(nc):
                c=np.array(mod[at+3*j:at+3*j+3],float); g=lum(c)
                if hot: w_=.12 if 'grey' in cfg or k in cfg.get('soft',()) else .35; c=(c*w_+g*(1-w_))*cfg['gain']*np.array([.93,1.0,1.10]); c=np.minimum(c+5,cfg.get('top',150))
                elif k in cfg.get('ice',()): c=np.array([.96,1.0,1.04])*(58+.52*min(g,128))
                elif k in cfg.get('soft',()): c=(c*.1+g*.9)*np.array([.95,1.0,1.08])
                elif 'ice_stone' in cfg: c=(c*.25+g*.75)*1.25
                elif 'grey' in cfg: c=(c*.12+g*.88)*1.15
                elif 'snow' in cfg and c[2]>1.15*max(c[0],c[1]*.9): c=(c*.15+g*.85)*np.array([.94,1.0,1.08])      # the water's blue light on its banks
                else: c=(c*.6+g*.4)*np.array([.92,1.0,1.14])
                mod[at+3*j:at+3*j+3]=bytes(int(min(255,max(0,x))) for x in c)
            at+=size
    if 'snow' in cfg:
        c=cfg['cap'][0]; o=8+24*c; assert len(raw)-pos in (0,4) and not any(raw[pos:]); del raw[pos:]; raw+=b'DRFT'+struct.pack('<I',c)        # winter.c: this texture adds
        mod=drift.add(mod,cfg,c,set(cfg.get('ice',()))|set(cfg.get('water',()))|{cfg.get('sky'),cfg.get('day')},set(cfg['dirt']),{k for k in snowy if snowy[k]<=.08 and k not in cfg['dirt']})
    if i==441: mod=ice.add_ice(mod)
    elif 'icicles' in cfg: mod=ice.add_ice(mod,want=cfg['icicles'],streams=0)
    raw+=b'\0'*(-len(raw)%8)
    na=lz_encode(bytes(raw)) if lzp else bytes(raw); nb=lz_encode(bytes(mod))
    assert S.decode(nb)[:len(mod)]==bytes(mod)
    txt=override.MAGIC+'\n'
    dup=DUPS[str(i)]
    blocks=[]
    for ids,o,nw in zip(dup,(a,b),(na,nb)): blocks+=[(x,o,nw) for x in ids]      # every byte-identical copy
    for x,o,nw in sorted(blocks,key=lambda q:q[0]): txt+=override.make_recipe(x,o,nw)
    (Path(sys.argv[1])/('%d.tofovr'%i)).write_text(txt,newline='\n')
    return i,cfg['name'],len(a),len(na),len(b),len(nb),'capped',capped
if __name__=='__main__': print(bake(int(sys.argv[2])))   # one stage per process: the icicles' dice start fresh
