"""Christmas.jpg from the render of christmas_scene.py (see there): mist, sky, glow of the lights, calm behind the title and the buttons."""
import bpy,sys,numpy as np
from pathlib import Path
src=sys.argv[sys.argv.index("--")+1]+"/christmas.exr"; out=str(Path(__file__).resolve().parent.parent/"Christmas.jpg")
def layers(path):
    import OpenImageIO as oiio
    i=oiio.ImageInput.open(path); r=[];
    while True:
        sp=i.spec(); a=np.array(i.read_image(oiio.FLOAT)).reshape(sp.height,sp.width,sp.nchannels); r+= [(n,a[...,k]) for k,n in enumerate(sp.channelnames)]
        if not i.seek_subimage(i.current_subimage()+1,0): break
    return dict(r)
L=layers(src); key=lambda e:[v for k,v in L.items() if k.endswith(e)][0]
c=np.stack([key("Combined."+x) for x in "RGB"],-1); al=key("Combined.A"); m=key("Mist.Z") if any(k.endswith("Mist.Z") for k in L) else key("Mist.X"); h,w=al.shape; k=w/734
y,x=np.mgrid[0:h,0:w]/k; rng=np.random.default_rng(4)
t=np.clip(y/300,0,1)[...,None]; top,mid,low=[np.array(v) for v in((.010,.009,.030),(.034,.026,.085),(.16,.095,.20))]
sky=np.where(t<.55,top+(mid-top)*(t/.55),mid+(low-mid)*((t-.55)/.45)**1.3)
n=lambda f,p:np.sin(x*f+p)+.5*np.sin(x*f*2.3+p*1.7)+.3*np.sin(x*f*4.1+p*.3)
_g=rng.random(4000)
def ray(u):
    r=0
    for s,a in((26,.5),(11,.3),(5,.2)):
        v=u/s+700; i=np.floor(v).astype(int); f=v-i; f=f*f*(3-2*f); r=r+a*(_g[i%4000]*(1-f)+_g[(i+1)%4000]*f)
    return r
for yy,am,wd,cA,cB,p in((150,11,34,(.10,.34,.30),(.30,.16,.52),.6),(108,14,42,(.16,.20,.46),(.36,.14,.46),2.9)): # a soft aurora
    e=yy+am*n(.0105,p)+18*(x/734-.5); d=e-y; b=np.where(d<0,np.exp(-(d/13)**2),np.exp(-d/wd))*(.55+.25*n(.021,p+1)*.6+.22*(ray(x+.10*(y-e))-.5)); b=np.clip(b,0,2)[...,None]; q=np.clip(d/70,0,1)[...,None]; sky=sky+b*(np.array(cA)*(1-q)+np.array(cB)*q)*.42
st=np.zeros((h,w))
for _ in range(230):
    a,b=rng.uniform(0,734),rng.uniform(0,250)**1; s=rng.uniform(.26,.40)*(1.5 if rng.random()<.05 else 1); v=.10+1.0*rng.random()**2.6; x0,x1,y0,y1=[int(v_) for v_ in(max(0,(a-4)*k),min(w,(a+4)*k),max(0,(b-4)*k),min(h,(b+4)*k))]; st[y0:y1,x0:x1]+=v*np.exp(-((x[y0:y1,x0:x1]-a)**2+(y[y0:y1,x0:x1]-b)**2)/(2*s*s))
sky+=st[...,None]*np.array([.85,.86,1.])*np.clip(1-y/260,0,1)[...,None]
fog=np.array([.125,.085,.19])
def compose(c,m,al,sky):
    mm=(np.clip(m,0,1)**.75*.86)[...,None]*al[...,None]; bright=np.clip(c.max(-1)-1,0,1)[...,None]
    return c*(1-mm*(1-bright*.7))+fog*mm+sky*(1-al[...,None])
def blur(a,s):
    h,w=a.shape[:2]; f=np.fft.rfft2(np.pad(a,((0,h),(0,w),(0,0)),mode="reflect"),axes=(0,1)); fy=np.fft.fftfreq(2*h)[:,None,None]; fx=np.fft.rfftfreq(2*w)[None,:,None]; return np.fft.irfft2(f*np.exp(-2*(np.pi*s)**2*(fy**2+fx**2)),axes=(0,1),s=(2*h,2*w))[:h,:w]
hot=lambda c:np.minimum(np.maximum(c-.9,0),9); bloom=lambda b:blur(b,2.2*k)*.24+blur(b,8*k)*.20+blur(b,26*k)*.17
sm=np.clip((y-395)/130,0,1); g=1-.80*sm*sm*(3-2*sm); g*=1-.35*np.exp(-((x-60)/110)**2-((y-20)/34)**2); vg=1-.34*np.clip(np.hypot((x-367)/470,(y-250)/360)-.45,0,1)**1.4; g=(g*vg)[...,None]
S=bpy.context.scene; S.view_settings.view_transform='AgX'; S.view_settings.look='AgX - Medium High Contrast'; S.view_settings.exposure=.25; I=S.render.image_settings; I.file_format='JPEG'; I.quality=93; I.color_mode='RGB'
def save(c,out):
    h,w=c.shape[:2]; c=np.clip(c,0,None).astype(np.float32); im=bpy.data.images.new("o",w,h,float_buffer=True); im.pixels.foreach_set(np.dstack([c,np.ones((h,w),np.float32)])[::-1].ravel()); im.save_render(out,scene=S); bpy.data.images.remove(im)
base=compose(c,m,al,sky); B=bloom(hot(base)); save((base+B)*g,out)
print("SAVED")
