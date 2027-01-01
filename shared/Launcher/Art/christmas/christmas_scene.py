"""The picture behind the launcher's cat at Christmas, made in Blender 5.2 (Cycles). Everything in it is built here.
Usage: blender -b --factory-startup -P christmas_scene.py -- <folder for the render> [percent] [samples]
       blender -b --factory-startup -P christmas_picture.py -- <that folder>   -> Christmas.jpg in the folder above this one
The cat is only here for its shadow: the launcher draws it (ChristmasScene.cs has the same camera and place)."""
import bpy,math,re,sys,numpy as np
from mathutils import Vector,Matrix
A=sys.argv[sys.argv.index("--")+1:]; OUT=A[0]+"/christmas"; PCT=int(A[1]) if len(A)>1 else 100; SPP=int(A[2]) if len(A)>2 else 200
from pathlib import Path
HERE=Path(__file__).resolve().parent; sys.path.insert(0,str(HERE)); import santa_hat
rng=np.random.default_rng(11); U=rng.uniform
bpy.ops.wm.read_factory_settings(use_empty=True); S=bpy.context.scene; C=S.collection
W,H=734,532; CAMZ=1.18; FPX=1020.; LOOK=1.02
def px(x,y,d): # window pixel at a distance -> world
    return Vector(((x-W/2)*d/FPX,-7+d,LOOK+(CAMZ-LOOK)*(1-d/7.)-(y-H/2)*d/FPX))
# ---------------------------------------------------------------- helpers
def mat(name,base=(.8,.8,.8),rough=.5,metal=0,emit=None,es=0,sss=0,sheen=0,coat=0,attr=None,trans=0,bump=None):
    m=bpy.data.materials.new(name); m.use_nodes=True; n=m.node_tree; b=n.nodes["Principled BSDF"]; I=b.inputs
    I["Base Color"].default_value=(*base,1); I["Roughness"].default_value=rough; I["Metallic"].default_value=metal
    if emit: I["Emission Color"].default_value=(*emit,1); I["Emission Strength"].default_value=es
    if sss: I["Subsurface Weight"].default_value=sss; I["Subsurface Radius"].default_value=(.5,.6,1.); I["Subsurface Scale"].default_value=.05
    if sheen: I["Sheen Weight"].default_value=sheen; I["Sheen Roughness"].default_value=.35
    I["Coat Weight"].default_value=coat; I["Transmission Weight"].default_value=trans
    if attr:
        a=n.nodes.new("ShaderNodeAttribute"); a.attribute_name=attr; n.links.new(a.outputs["Color"],I["Base Color"])
    if bump:
        sc,st=bump; t=n.nodes.new("ShaderNodeTexNoise"); t.inputs["Scale"].default_value=sc; t.inputs["Detail"].default_value=6
        g=n.nodes.new("ShaderNodeTexCoord"); n.links.new(g.outputs["Object"],t.inputs["Vector"])
        q=n.nodes.new("ShaderNodeBump"); q.inputs["Strength"].default_value=st; q.inputs["Distance"].default_value=.02; n.links.new(t.outputs["Fac"],q.inputs["Height"]); n.links.new(q.outputs["Normal"],I["Normal"])
    return m
def mesh(name,v,f,m,col=None,smooth=False,parent=None,coll=C):
    v=np.asarray(v,dtype=np.float32); f=np.asarray(f,dtype=np.int32); k=f.shape[1]; me=bpy.data.meshes.new(name)
    me.vertices.add(len(v)); me.vertices.foreach_set("co",v.ravel()); me.loops.add(f.size); me.loops.foreach_set("vertex_index",f.ravel())
    me.polygons.add(len(f)); me.polygons.foreach_set("loop_start",np.arange(0,f.size,k,dtype=np.int32))
    me.polygons.foreach_set("use_smooth",np.full(len(f),smooth))
    if col is not None:
        a=me.color_attributes.new("col","FLOAT_COLOR","POINT"); a.data.foreach_set("color",np.c_[col,np.ones(len(col))].astype(np.float32).ravel())
    me.update(calc_edges=True); me.materials.append(m); o=bpy.data.objects.new(name,me); coll.objects.link(o); o.parent=parent; return o
def lathe(prof,n=24):
    p=np.array(prof,float); a=np.linspace(0,2*np.pi,n,endpoint=False); v=np.array([[r*np.cos(t),r*np.sin(t),z] for r,z in p for t in a]); f=[]
    for i in range(len(p)-1):
        for j in range(n): k=(j+1)%n; f.append([i*n+j,i*n+k,(i+1)*n+k,(i+1)*n+j])
    return v,np.array(f)
def box(c,s,rot=0):
    c=np.array(c,float);s=np.array(s,float)/2; v=np.array([[x,y,z] for x in(-1,1) for y in(-1,1) for z in(-1,1)])*s
    R=np.array(Matrix.Rotation(rot,3,'Z')); return v@R.T+c,np.array([[0,1,3,2],[4,6,7,5],[0,4,5,1],[2,3,7,6],[0,2,6,4],[1,5,7,3]])
def join(parts):
    v=[];f=[];k=0
    for a,b in parts: v.append(a); f.append(np.asarray(b)+k); k+=len(a)
    return np.concatenate(v),np.concatenate(f)
def bevel(o,w,seg=3):
    b=o.modifiers.new("b","BEVEL"); b.width=w; b.segments=seg
def tube(pts,r,m,name="tube",parent=None,cyc=False):
    cu=bpy.data.curves.new(name,"CURVE"); cu.dimensions="3D"; cu.bevel_depth=r; cu.bevel_resolution=3; s=cu.splines.new("POLY"); s.points.add(len(pts)-1)
    for p,q in zip(s.points,pts): p.co=(*q,1)
    s.use_cyclic_u=cyc; o=bpy.data.objects.new(name,cu); cu.materials.append(m); C.objects.link(o); o.parent=parent; return o
def nz(v): return v/np.maximum(np.linalg.norm(v,axis=-1,keepdims=True),1e-9)
def light(kind,loc,col,e,size=.1,name="l",target=None):
    l=bpy.data.lights.new(name,kind); l.color=col; l.energy=e
    if kind=="AREA": l.size=size
    elif kind=="SUN": l.angle=size
    else: l.shadow_soft_size=size
    o=bpy.data.objects.new(name,l); o.location=loc; C.objects.link(o)
    if target is not None: o.rotation_euler=(Vector(target)-Vector(loc)).to_track_quat('-Z','Y').to_euler()
    o.visible_camera=False; return o
# smooth value noise
G=rng.random((256,256))
def noise(x,y,s):
    x=np.asarray(x)*s+91.3;y=np.asarray(y)*s+37.7; i=np.floor(x).astype(int);j=np.floor(y).astype(int);u=x-i;v=y-j;u=u*u*(3-2*u);v=v*v*(3-2*v);g=lambda a,b:G[a%256,b%256]
    return (g(i,j)*(1-u)+g(i+1,j)*u)*(1-v)+(g(i,j+1)*(1-u)+g(i+1,j+1)*u)*v
# ---------------------------------------------------------------- places
CAT=px(292,0,7.0); CATX,CATY=CAT.x,CAT.y; TREE=px(540,0,8.7); TX,TY=TREE.x,TREE.y
prints=[]
for i in range(15):
    t=i/14; x=-3.3+(CATX-.5+3.3)*t; y=1.9-1.6*t+.25*math.sin(t*4)+(.0 if i%2 else .2); prints.append((x,y))
def ground(x,y):
    h=.16*(noise(x,y,.45)-.5)+.05*(noise(x,y,1.5)-.5)+.014*(noise(x,y,6)-.5)
    h=h*np.clip(.35+np.hypot(x-CATX,y-CATY)*.6,0,1)
    h+=.10*np.exp(-(((x-TX)**2+(y-TY)**2)/.55)); h+=np.clip(y-7,0,99)*.035
    h+=.035*np.exp(-(((x-CATX-.05)**2+(y-CATY-.25)**2)/.30))
    for a,b in prints:
        d=np.maximum(np.abs(x-a),np.abs(y-b)*.9); h=h-.085/(1+np.exp(np.minimum((d-.075)*130,50)))+.018*np.exp(-((d-.11)/.025)**2)
    return h
snow=mat("snow",(.86,.88,.95),.62,sss=.35,bump=(55,.35)); snow2=mat("snow2",(.88,.9,.96),.6,sss=.3)
for (x0,x1,nx,y0,y1,ny) in [(-4.2,4.2,1300,-5.,3.4,900),(-30,30,300,3.35,42,200)]:
    X,Y=np.meshgrid(np.linspace(x0,x1,nx),np.linspace(y0,y1,ny)); Z=ground(X,Y); i=np.arange(nx*ny).reshape(ny,nx)
    mesh("ground",np.c_[X.ravel(),Y.ravel(),Z.ravel()],np.c_[i[:-1,:-1].ravel(),i[:-1,1:].ravel(),i[1:,1:].ravel(),i[1:,:-1].ravel()],snow,smooth=True)
# ---------------------------------------------------------------- spruce
def spruce(hh,rr,whorls,seed):
    r=np.random.default_rng(seed); sec=[];wood=[];tips=[]
    for w in range(whorls):
        t=(w+.25)/whorls; z=hh*(1-t*.93); n=int(6+8*t); off=r.random()*6.3
        for j in range(n):
            a=off+(j+r.uniform(-.3,.3))/n*6.283; L=rr*(.07+.93*t**.88)*r.uniform(.84,1.09); el=math.radians(52-66*t**.6+r.uniform(-5,5))
            dh=np.array([math.cos(a),math.sin(a),0]); up=np.array([0,0,1.])
            P=lambda s:np.array([0,0,z+r.uniform(0,0)])+dh*L*s*math.cos(el)+up*(L*s*math.sin(el)-L*.20*s*s*t+L*.13*s**4)
            wood.append([P(s) for s in np.linspace(0,1,6)]); tips.append((P(.93),t,a))
            s=.10 if t<.3 else .2
            while s<1:
                p=P(s); d=nz(P(min(s+.05,1.05))-P(s-.05)); side=np.cross(d,up); side=nz(side)
                for sg in(-1,1):
                    ang=math.radians(r.uniform(38,62)); l=min(.34,(.075+.5*(1-s)*L))*r.uniform(.75,1.15)
                    dd=nz(d*math.cos(ang)+side*sg*math.sin(ang)+up*r.uniform(-.28,.06)); sec.append((p,dd,l,s,t))
                s+=r.uniform(.038,.062)/max(L,.12)
            sec.append((P(.97),nz(P(1)-P(.9)),.10+.05*t,1,t))
    for k in range(5): sec.append((np.array([0,0,hh*.955+k*.012]),nz(np.array([r.normal()*.25,r.normal()*.25,1])),.13,1,0))
    # tertiary twigs
    O=np.array([s[0] for s in sec]);Dv=np.array([s[1] for s in sec]);L=np.array([s[2] for s in sec]);SS=np.array([s[3] for s in sec])
    up=np.array([0,0,1.]); tw=[(O,Dv,L,SS)]
    for f in np.arange(.22,.95,.16):
        for sg in(-1,1):
            k=(L>.1)&(r.random(len(L))<.93); side=nz(np.cross(Dv[k],up)); a=np.radians(r.uniform(35,60,k.sum()))[:,None]
            d=nz(Dv[k]*np.cos(a)+sg*side*np.sin(a)+up*r.uniform(-.2,.1,(k.sum(),1))); tw.append((O[k]+Dv[k]*(L[k]*f)[:,None],d,np.maximum(.04,L[k]*(1-f)*.62),SS[k]))
    O,Dv,L,SS=[np.concatenate(x) for x in zip(*tw)]
    per=np.maximum(10,(L*330).astype(int)); idx=np.repeat(np.arange(len(L)),per); m=len(idx); u=r.random(m)
    p=O[idx]+Dv[idx]*(u*L[idx])[:,None]; side=nz(np.cross(Dv[idx],up)); upv=np.cross(side,Dv[idx]); ph=r.normal(.0,1.15,m)+np.where(r.random(m)<.5,0,np.pi)
    ph=np.where(np.sin(ph)<-.35,-ph,ph); out=side*np.cos(ph)[:,None]+upv*np.sin(ph)[:,None]; an=np.radians(r.uniform(32,62,m))[:,None]
    d=nz(Dv[idx]*np.cos(an)+out*np.sin(an)); nl=r.uniform(.022,.037,m)[:,None]; wd=nz(np.cross(d,r.normal(size=(m,3))))*r.uniform(.0013,.0021,m)[:,None]
    v=np.stack([p-wd,p+wd,p+d*nl+wd*.45,p+d*nl-wd*.45],1).reshape(-1,3); f=np.arange(4*m).reshape(-1,4)
    hue=r.random(len(L))[idx]; g=np.stack([.020+.022*hue,.070+.055*hue,.040+.018*hue],1)*r.uniform(.7,1.3,(m,1))*(.55+.6*SS[idx])[:,None]
    fr=noise(p[:,0]*1.3+p[:,2],p[:,1]*1.3-p[:,2]*.6,5); white=(np.sin(ph)>.15)&(r.random(m)<np.clip((fr-.35)*1.9,.04,.85)*np.clip(SS[idx]*1.3,.2,1)); g[white]=np.array([.72,.77,.86])*r.uniform(.8,1.1,(white.sum(),1))
    # lumps of snow lying on the boughs
    import bmesh; bm=bmesh.new(); bmesh.ops.create_icosphere(bm,subdivisions=2,radius=1); ico=np.array([x.co for x in bm.verts]); fac=np.array([[q.index for q in x.verts] for x in bm.faces]); bm.free()
    sv=[];sf=[];k=0
    for (q,dd,l,s,t) in sec:
        if s<.3 or r.random()>.40 or noise(q[0]+q[2]*.7,q[1]-q[2],3)<.40: continue
        side=nz(np.cross(dd,up)); uu=np.cross(side,dd); a=l*r.uniform(.30,.5); b=r.uniform(.016,.034)*(.6+.6*t); c=b*r.uniform(.5,.75)
        n=1+.28*np.sin(ico@r.normal(size=3)*3+r.random()*6)[:,None]; w=ico*n; w=w*[a,b,c]; w[:,2]=np.maximum(w[:,2],-c*.35)-w[:,0]**2*1.2
        sv.append(q+dd*l*r.uniform(.45,.6)+up*.014+w[:,:1]*dd+w[:,1:2]*side+w[:,2:]*uu); sf.append(fac+k); k+=len(ico)
    return v,f,np.repeat(g,4,axis=0),np.concatenate(sv),np.concatenate(sf),wood,tips
TH,TR=2.34,1.07
needle=mat("needle",rough=.55,attr="col"); bark=mat("bark",(.055,.035,.024),.9,bump=(40,.8))
v,f,g,sv,sf,wood,tips=spruce(TH,TR,27,5); parts=[]
for w in wood:
    w=np.array(w); d=nz(w[-1]-w[0]); s=nz(np.cross(d,[0,0,1])); u=np.cross(s,d); rad=np.linspace(.013,.003,len(w)); ring=[]
    for p,q in zip(w,rad): ring+= [p+q*(s*math.cos(a)+u*math.sin(a)) for a in np.linspace(0,6.283,5,endpoint=False)]
    parts.append((np.array(ring),np.array([[i*5+j,i*5+(j+1)%5,(i+1)*5+(j+1)%5,(i+1)*5+j] for i in range(len(w)-1) for j in range(5)])))
parts.append(lathe([(.075,-.1),(.06,.15),(.045,1.2),(.02,2.3),(.006,TH)],12)); wv,wf=join(parts)
tree=[mesh("needles",v,f,needle,g),mesh("boughsnow",sv,sf,snow2,smooth=True),mesh("wood",wv,wf,bark,smooth=True)]
tz=float(ground(np.array(TX),np.array(TY)))-.07
for o in tree: o.location=(TX,TY,tz)
print("needles",len(f))
for i in range(70):
    y=U(9,34); x=U(-1,1)*(3+y*.62); s=U(.95,1.55)*(1+max(0,y-16)*.012)
    if (-6.6<x<-1.6 and y<15) or (abs(x+.2)<1.9 and y<20): continue
    if abs(x)<3: s*=.75
    for o in tree[:2]:
        q=bpy.data.objects.new("far",o.data); C.objects.link(q); q.location=(x,y,float(ground(np.array(x),np.array(y)))-.2); q.scale=(s*U(.85,1.1),)*2+(s,); q.rotation_euler=(0,0,i*1.7)
# ---------------------------------------------------------------- tree decoration
warm=(1,.42,.10); led=mat("led",(1,.8,.5),.3,emit=warm,es=15); wire=mat("wire",(.012,.03,.018),.5)
def env(z,k=1): # radius of the tree at a height
    t=1-z/TH; t=(t/.93); return TR*(.07+.93*max(t,0)**.88)*k
turns=11; pts=[];bul=[]
for i in range(2600):
    q=i/2599; t=.05+.90*q**.62; z=TH*(1-t*.93); a=q*turns*6.283+2; rr=env(z)*(.86+.05*math.sin(a*5.3)); el=52-66*t**.6; zz=z+rr*math.sin(math.radians(el))*.75-.10*rr*t+.02*math.sin(a*7)
    pts.append(Vector((TX+rr*math.cos(a)*.97,TY+rr*math.sin(a)*.97,tz+zz)))
tube(pts,.0035,wire); acc=0
b,bf=lathe([(0,-.013),(.008,-.009),(.0105,0),(.007,.011),(0,.017)],10); L=[]
for p,q in zip(pts,pts[1:]):
    acc+=(q-p).length
    if acc>.125: acc=0; o=np.array(q)+rng.normal(size=3)*.008; L.append((b+o,bf))
lv,lf=join(L); mesh("leds",lv,lf,led,smooth=True); print("leds",len(L))
mats=[mat("red",(.42,.008,.014),.13,.55,coat=1),mat("gold",(.85,.47,.13),.17,1),mat("lav",(.36,.25,.70),.15,.7,coat=1),mat("frost",(.75,.73,.82),.32,.5)]
capm=mat("cap",(.8,.58,.25),.3,1); sp=lathe([(math.sin(a)*1.,-math.cos(a)) for a in np.linspace(0,math.pi,25)],40)
fr=[q for q in tips if q[1]>.16 and math.sin(q[2])<.25]; rng.shuffle(fr); used=[]; k=0
for p,t,a in fr:
    p=np.array(p)+[TX,TY,tz]; rad=.035+.030*t
    if any(np.linalg.norm(p-u)<.235+.07*t for u in used): continue
    used.append(p); c=p+[0,0,-rad-.03]; c[1]-=.02; mesh("ball",sp[0]*rad+c,sp[1],mats[[0,1,0,2,1,3][k%6]],smooth=True); cv,cf=lathe([(0,.022),(.3*rad,.02),(.3*rad,-.004)],14); mesh("cap",cv+c+[0,0,rad],cf,capm); k+=1
print("balls",k)
# star
pv=[];n=10
for i in range(n): a=math.pi/2+i*math.pi/5; q=.155 if i%2==0 else .068; pv.append([q*math.cos(a),0,q*math.sin(a)])
pv+= [[0,-.045,0],[0,.045,0]]; pf=[[i,(i+1)%n,10] for i in range(n)]+[[(i+1)%n,i,11] for i in range(n)]
star=mat("star",(1,.55,.13),.25,1,emit=(1,.42,.07),es=.9); so=mesh("star",np.array(pv)+[TX,TY-.02,tz+TH+.10],pf,star)
light("POINT",(TX,TY-.25,tz+TH+.12),(1,.6,.25),2.2,.1)
for z,e in((.40,15),(.9,11),(1.4,7),(1.9,3)):
    for a in(-2.5,-1.57,-.6): r=env(z)*1.12; light("POINT",(TX+r*math.cos(a),TY+r*math.sin(a),tz+z),(1,.55,.22),e*.33,.16)
# ---------------------------------------------------------------- presents
def gift(x,y,s,rot,paper,rib,z=None):
    z=float(ground(np.array(x),np.array(y)))-.03 if z is None else z; e=bpy.data.objects.new("g",None); C.objects.link(e); e.location=(x,y,z); e.rotation_euler=(0,0,rot); w,d,h=s
    o=mesh("gift",*box((0,0,h/2),s),paper,parent=e); bevel(o,.008); t=.16*min(w,d)
    for q in((t,d+.006,h+.006),(w+.006,t,h+.006)): bevel(mesh("rib",*box((0,0,h/2),q),rib,parent=e),.004,2)
    for k in range(6):
        a=k*math.pi/3+.4; R=.34*min(w,d); loop=[]
        for i in range(15): u=i/14; l=math.sin(u*math.pi); loop.append((R*l*(.75+.25*math.cos(u*6.28)),.26*R*math.sin(u*6.283),R*.62*(u if u<.5 else 1-u)*1.9*(1 if u<.5 else .55)))
        vv=[];
        for i,(a0,b0,c0) in enumerate(loop):
            for sg in(-1,1): X=a0;Y=sg*t*.42; vv.append([X*math.cos(a)-Y*math.sin(a),X*math.sin(a)+Y*math.cos(a),h+.012+c0+.008*(i>7)])
        q=mesh("bow",vv,[[2*i,2*i+1,2*i+3,2*i+2] for i in range(14)],rib,smooth=True,parent=e); q.modifiers.new("s","SOLIDIFY").thickness=.003
    mesh("knot",sp[0]*[t*.5,t*.5,t*.38]+[0,0,h+.03],sp[1],rib,smooth=True,parent=e); return z+h
P=[mat("pred",(.38,.012,.02),.42,coat=.25),mat("pcream",(.74,.66,.55),.55),mat("pviol",(.20,.13,.42),.4,coat=.25),mat("pgreen",(.02,.12,.07),.42,coat=.2)]
Rg=mat("rgold",(.86,.55,.20),.28,.9); Rr=mat("rred",(.5,.012,.02),.35,sheen=.4); Rw=mat("rwhite",(.85,.83,.86),.38)
g1=px(448,0,7.75); g2=px(628,0,7.7); g3=px(560,0,7.35); g4=px(505,0,7.62)
gift(g1.x,g1.y,(.40,.36,.30),.35,P[0],Rg); gift(g2.x,g2.y,(.46,.40,.36),-.3,P[2],Rw); gift(g3.x,g3.y,(.34,.28,.19),.15,P[1],Rr); gift(g4.x,g4.y,(.26,.26,.26),-.5,P[3],Rg)
# ---------------------------------------------------------------- lantern
l=px(118,0,6.75); lx,ly=l.x,l.y; lz=float(ground(np.array(lx),np.array(ly)))-.02; iron=mat("iron",(.02,.02,.024),.38,.9); parts=[box((0,0,.02),(.27,.27,.04)),box((0,0,.055),(.22,.22,.03)),box((0,0,.43),(.25,.25,.025))]
for x in(-1,1):
    for y in(-1,1): parts.append(box((x*.095,y*.095,.24),(.018,.018,.36)))
for z in(.17,.32):
    for q in((.19,.008),(.008,.19)):
        for sg in(-1,1): parts.append(box(((0 if q[0]>.1 else sg*.095),(sg*.095 if q[0]>.1 else 0),z),(q[0],q[1],.008)))
lo=mesh("lantern",*join(parts),iron); bevel(lo,.003,2); lo.location=(lx,ly,lz); lo.rotation_euler=(0,0,.35)
rv,rf=lathe([(.17,.44),(.075,.56),(.045,.57),(.045,.60),(0,.61)],4); ro=mesh("roof",rv,rf,iron); ro.location=(lx,ly,lz); ro.rotation_euler=(0,0,.35+math.pi/4)
rs=mesh("roofsnow",sp[0]*[.10,.10,.04]+[0,0,.555],sp[1],snow2,smooth=True); rs.location=(lx,ly,lz)
tube([(lx+.055*math.cos(a),ly,lz+.645+.055*math.sin(a)) for a in np.linspace(0,6.283,24,endpoint=False)],.006,iron,cyc=True)
cv,cf=lathe([(0,.07),(.046,.07),(.046,.20),(.04,.207),(0,.2)],20); mesh("candle",cv+[lx,ly,lz],cf,mat("wax",(.85,.72,.52),.5,emit=(1,.45,.12),es=.8),smooth=True)
cv,cf=lathe([(0,.212),(.011,.226),(.013,.24),(.006,.27),(0,.295)],12); mesh("flame",cv+[lx,ly,lz],cf,mat("flame",(1,.7,.3),emit=(1,.52,.15),es=170),smooth=True)
light("POINT",(lx,ly,lz+.26),(1,.52,.2),17,.03)
# ---------------------------------------------------------------- cabin, far away
cx,cy=-4.55,10.5; cz=float(ground(np.array(cx),np.array(cy)))-.1; e=bpy.data.objects.new("cab",None); C.objects.link(e); e.location=(cx,cy,cz); e.rotation_euler=(0,0,.42); log=mat("log",(.11,.055,.03),.8); win=mat("win",(1,.6,.2),emit=(1,.50,.16),es=9); parts=[]
for i in range(8):
    z=.13+i*.24
    for y in(-1.1,1.1): parts.append(box((0,y,z),(3.1,.2,.22)))
    for x in(-1.4,1.4): parts.append(box((x,0,z+.02),(.2,2.5,.22)))
bevel(mesh("logs",*join(parts),log,parent=e),.05,2)
for sg in(-1,1):
    for m,th,o in((log,.1,0),(snow2,.24,.15)):
        q=mesh("roof",*box((0,0,0),(3.7,1.95,th)),m,parent=e); q.location=(0,sg*.74,2.42+o); q.rotation_euler=(-sg*.72,0,0); bevel(q,.09 if o else .02)
mesh("gable",[[x,y,z] for x in(-1.42,1.42) for y,z in((-1.15,1.95),(1.15,1.95),(0,2.95))],[[0,1,2],[3,5,4]],log,parent=e)
mesh("win",*join([box((-.75,-1.21,1.12),(.55,.03,.6)),box((.8,-1.21,1.12),(.55,.03,.6)),box((1.51,0,1.12),(.03,.6,.6))]),win,parent=e)
mesh("frame",*join([box((x,-1.235,1.12),s) for x in(-.75,.8) for s in((.05,.03,.64),(.6,.03,.05))]+[box((.03,-1.22,.75),(.55,.05,1.35))]),mat("dark",(.05,.025,.015),.7),parent=e)
mesh("chim",*box((.8,.5,3.05),(.42,.42,1.1)),mat("stone",(.2,.19,.2),.9),parent=e); mesh("chs",*box((.8,.5,3.65),(.5,.5,.14)),snow2,parent=e)
light("POINT",(cx-.5,cy-2.1,cz+1.1),(1,.5,.18),95,.3)
# ---------------------------------------------------------------- lights across the top, fir in the corners
pegs=[(-22,30),(178,52),(372,44),(566,52),(756,30)]; d0=5.9; glass=mat("bulb",(1,.72,.38),.12,emit=(1,.50,.15),es=7,coat=1); sock=mat("sock",(.015,.05,.03),.4); B=[];K=[]
bv,bf=lathe([(0,-.062),(.008,-.056),(.0185,-.036),(.0215,-.02),(.0165,-.004),(.011,.002)],18); kv,kf=lathe([(.0125,-.004),(.0125,.018),(0,.019)],12)
for i in range(4):
    a,b_=pegs[i],pegs[i+1]; cur=[]
    for j in range(41): t=j/40; cur.append(px(a[0]+(b_[0]-a[0])*t,a[1]+(b_[1]-a[1])*t+17*4*t*(1-t),d0+.12*math.sin(i*2+t*3)))
    tube(cur,.0042,wire)
    for j in range(7):
        p=np.array(cur[int((j+.5)/7*40)]); R=np.array(Matrix.Rotation(U(-.25,.25),3,'Y')@Matrix.Rotation(U(-.2,.2),3,'X')); B.append((bv@R.T+p-[0,0,.012],bf)); K.append((kv@R.T+p-[0,0,.012],kf))
mesh("bulbs",*join(B),glass,smooth=True); mesh("socks",*join(K),sock,smooth=True)
# ---------------------------------------------------------------- the launcher's cat
t=(HERE.parent/"WhiteCat.xaml").read_text(encoding="utf-8"); num=lambda s:np.array([float(q) for q in re.split(r"[ ,]+",s.strip())]).reshape(-1,3)
neck=num(re.search(r'"Neck">([^<]+)',t)[1])[0]; swap=lambda a:np.stack([a[:,0],-a[:,2],a[:,1]],1); ib,ih=t.index('x:Key="Body"'),t.index('x:Key="Head"')
def part(s,o0):
    vs=[];fs=[];cs=[];k=0
    for q in re.findall(r"<GeometryModel3D>.*?</GeometryModel3D>",s,re.S):
        h=re.search(r'Brush="#FF(\w{6})"',q)[1]; c=np.array([int(h[i:i+2],16)/255 for i in(0,2,4)]); c=np.where(c<.04045,c/12.92,((c+.055)/1.055)**2.4); p=swap(num(re.search(r'Positions="([^"]+)"',q)[1]))-o0
        vs.append(p); fs.append(num(re.search(r'TriangleIndices="([^"]+)"',q)[1]).astype(int)+k); cs.append(np.tile(c,(len(p),1))); k+=len(p)
    return np.concatenate(vs),np.concatenate(fs),np.concatenate(cs)
fur=mat("fur",rough=.75,sheen=.35,attr="col"); n0=swap(neck[None])[0]; bo=part(t[ib:ih],0*n0); he=part(t[ih:],n0); top=max(bo[0][:,2].max(),(he[0]+n0)[:,2].max()); low=bo[0][:,2].min(); sc=1.90/(top-low)
root=bpy.data.objects.new("cat",None); C.objects.link(root); root.scale=(sc,)*3; mid=(bo[0].max(0)+bo[0].min(0))/2
root.rotation_euler=(0,0,math.radians(-20)); off=Matrix.Rotation(math.radians(-20),3,'Z')@Vector((mid[0],mid[1],0))*sc; root.location=(CATX-off.x,CATY-off.y+.25,float(ground(np.array(CATX),np.array(CATY)))-low*sc-.012)
mesh("body",*bo[:2],fur,bo[2],parent=root); head=bpy.data.objects.new("head",None); C.objects.link(head); head.parent=root; head.location=n0
yaw,pit=9,-2; head.rotation_mode='QUATERNION'; head.rotation_quaternion=(Matrix.Rotation(math.radians(yaw),3,'Z')@Matrix.Rotation(math.radians(pit),3,'X')).to_quaternion()
mesh("headm",*he[:2],fur,he[2],parent=head)
hq=list(santa_hat.faces()); mesh("hat",[p for q,_ in hq for p in q],[[k,k+1,k+2,k+3] for k in range(0,4*len(hq),4)],fur,np.repeat(np.array([c for _,c in hq])**2.2,4,axis=0),parent=head)
for o in bpy.data.objects:
    if o.name.split(".")[0] in("body","headm","hat"): o.visible_camera=False   # the launcher draws the cat itself; here it only throws its shadow
print("the cat stands at",tuple(root.location),"scale",sc)
# ---------------------------------------------------------------- light, camera, render
light("AREA",(-3.2,-5.5,4.2),(.84,.81,1.),96,3.2,"key",(CATX,CATY,1)); light("SUN",(-6,9,7),(.50,.56,1.),1.5,.05,"moon",(0,0,.6)); light("AREA",(2.8,-3.2,1.1),(1,.62,.34),26,1.6,"fill",(CATX,CATY,1.1))
w=bpy.data.worlds.new("w"); S.world=w; w.use_nodes=True; w.node_tree.nodes["Background"].inputs[0].default_value=(.105,.10,.24,1); w.node_tree.nodes["Background"].inputs[1].default_value=.55; w.mist_settings.start=10; w.mist_settings.depth=26; w.mist_settings.falloff='LINEAR'
cam=bpy.data.cameras.new("c"); co=bpy.data.objects.new("c",cam); C.objects.link(co); S.camera=co; co.location=(0,-7,CAMZ); co.rotation_euler=(Vector((0,0,LOOK))-co.location).to_track_quat('-Z','Y').to_euler()
cam.sensor_width=36; cam.lens=36*FPX/W; cam.dof.use_dof=True; cam.dof.focus_distance=7.25; cam.dof.aperture_fstop=cam.lens/1000/.062
R=S.render; R.engine='CYCLES'; R.resolution_x=W*2; R.resolution_y=H*2; R.resolution_percentage=PCT; R.film_transparent=True; S.cycles.samples=SPP; S.cycles.use_denoising=True; S.cycles.max_bounces=7; S.cycles.sample_clamp_indirect=6; S.cycles.device='GPU'
pr=bpy.context.preferences.addons['cycles'].preferences; pr.compute_device_type='OPTIX'; pr.get_devices()
for d in pr.devices: d.use=d.type=='OPTIX'
S.cycles.denoiser='OPENIMAGEDENOISE'; S.view_layers[0].use_pass_mist=True
im=R.image_settings; im.media_type='MULTI_LAYER_IMAGE' if hasattr(im,'media_type') else None; im.file_format='OPEN_EXR_MULTILAYER'; im.color_depth='16'
R.filepath=OUT; bpy.ops.render.render(write_still=True); print("DONE")
