# asset.py name map x0,y0,z0,x1,y1,z1 scale [drop] [texmap] [base_z] : a standalone, centred brush model
# Crops the decompiled map to the box (terrain textures dropped, id textures renamed), scales it,
# moves the footprint centre to the origin and the base (base_z, or the lowest brush) to z=0, adds a
# foundation, compiles and lights it, and writes the result to out/<name>.bsp plus a preview gdb.
import sys,pickle,subprocess,os,math,numpy as np,mapio
S=os.path.dirname(os.path.abspath(__file__))
name,m,box,scale=sys.argv[1],sys.argv[2],[float(v) for v in sys.argv[3].split(',')],float(sys.argv[4])
DROP=set(sys.argv[5].split(',')) if len(sys.argv)>5 and sys.argv[5] else set()
DROP|={'skip','clip','trigger','hint','hintskip','origin'}
TEXMAP=dict(kv.split('=') for kv in sys.argv[6].split(',')) if len(sys.argv)>6 and sys.argv[6] else {}
base_z=float(sys.argv[7]) if len(sys.argv)>7 else None
IDTEX=set(open(f'{S}/idtex.txt').read().split())
ents,rec=pickle.load(open(f'{S}/mj/m{m}.pkl','rb'))
lo,hi=np.array(box[:3]),np.array(box[3:])
SKIPCLS=('trigger_','info_','path_','func_train','func_door','func_button','func_plat','func_movewall','func_rotate','rotate_object','func_breakable')
keep=[]
for ei,bi,mn,mx in rec:
    cls=dict(ents[ei][0]).get('classname','')
    if cls.startswith(SKIPCLS) or not ((mn>=lo-1).all() and (mx<=hi+1).all()): continue
    tx=[l.split(') ',3)[3].split()[0].lower() for l in ents[ei][1][bi] if l.startswith('(')]
    if any(t in DROP or t.startswith('*') or t.startswith('sky') or t.startswith('{') and t in DROP for t in tx): continue
    keep.append((ei,bi,mn,mx))
# keep the connected mass: brushes whose boxes touch (2 units slack), components of a fair size
N=len(keep); par=list(range(N))
def find(i):
    while par[i]!=i: par[i]=par[par[i]]; i=par[i]
    return i
A=np.array([k[2] for k in keep]); B=np.array([k[3] for k in keep])
for i in range(N):
    t=((A[i]-2<=B)&(B[i]+2>=A)).all(1)
    for j in np.nonzero(t)[0]:
        if j>i: par[find(i)]=find(j)
vol={}
for i in range(N): r=find(i); vol[r]=vol.get(r,0)+np.prod(np.maximum(B[i]-A[i],1))
big=max(vol.values()); minfrac=float(os.environ.get('MINFRAC','0.03'))
keep=[k for i,k in enumerate(keep) if vol[find(i)]>=big*minfrac]
bmn=np.min([k[2] for k in keep],0); bmx=np.max([k[3] for k in keep],0)
cx,cy=(bmn[0]+bmx[0])/2,(bmn[1]+bmx[1])/2; bz=base_z if base_z is not None else bmn[2]
shift=np.array([-cx*scale,-cy*scale,-bz*scale])
out=['{','"classname" "worldspawn"',f'"wad" "mj4m{m}.wad"','"mapversion" "220"','"_minlight" "56"','"_dirt" "1"','"_dirtscale" "1.5"']
used=set(); n=0; vis=[]; boxes=[]
for ei,bi,mn,mx in keep:
    f=mapio.rebuild(ents[ei][1][bi],shift=shift,texmap=TEXMAP,scale=scale)
    if not f: continue
    for l in f: used.add(l.split(') ',3)[3].split()[0].lower())
    vis+=['{']+f+['}']; n+=1
    a=mn*scale+shift; b=mx*scale+shift
    boxes.append((a,b))
# collision: boxes round the bigger brushes (thin spires and trim stay walk-through), merged when nested
def bx(a,b,tex='clip'):
    (x0,y0,z0),(x1,y1,z1)=[[round(float(v)) for v in q] for q in (a,b)]
    if x1-x0<2 or y1-y0<2 or z1-z0<2: return []
    return ['{',f'( {x0} {y0} {z0} ) ( {x0+1} {y0} {z0} ) ( {x0} {y0+1} {z0} ) {tex} [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1',
        f'( {x1} {y1} {z1} ) ( {x1} {y1+1} {z1} ) ( {x1+1} {y1} {z1} ) {tex} [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1',
        f'( {x0} {y0} {z0} ) ( {x0} {y0} {z0+1} ) ( {x0+1} {y0} {z0} ) {tex} [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1',
        f'( {x1} {y1} {z1} ) ( {x1+1} {y1} {z1} ) ( {x1} {y1} {z1+1} ) {tex} [ 1 0 0 0 ] [ 0 0 -1 0 ] 0 1 1',
        f'( {x0} {y0} {z0} ) ( {x0} {y0+1} {z0} ) ( {x0} {y0} {z0+1} ) {tex} [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1',
        f'( {x1} {y1} {z1} ) ( {x1} {y1} {z1+1} ) ( {x1} {y1+1} {z1} ) {tex} [ 0 1 0 0 ] [ 0 0 -1 0 ] 0 1 1','}']
vols=[np.prod(np.maximum(b-a,0)) for a,b in boxes]; tot=sum(vols)
minsz=float(os.environ.get('CLIPMIN','14'))
cl=[(a,b) for (a,b),v in zip(boxes,vols) if min((b-a)[:2])>=minsz and v>=tot*float(os.environ.get('CLIPFRAC','0.002'))]
cl2=[c for i,c in enumerate(cl) if not any(j!=i and (cl[j][0]<=c[0]+0.5).all() and (cl[j][1]>=c[1]-0.5).all() for j in range(len(cl)))]
for a,b in cl2: out+=bx(a,b)
bad=sorted(t for t in used if t in IDTEX)
if bad: print('id textures left:',bad); sys.exit(2)
ext=(bmx-bmn)*scale; ext[2]=(bmx[2]-bz)*scale
PL=os.environ.get('PLINTH')  # "radius,top,texture"
if PL:
    pr,pt,ptex=PL.split(','); pr=float(pr); pt=float(pt)
    k=pr*math.tan(math.pi/8); pts=[]
    for i in range(8):
        a=math.pi/8+i*math.pi/4; pts.append((pr/math.cos(math.pi/8)*math.cos(a),pr/math.cos(math.pi/8)*math.sin(a)))
    fl=[]
    bot=-96.0
    fl.append(f'( 0 0 {bot} ) ( 1 0 {bot} ) ( 0 1 {bot} ) {ptex} [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1')
    fl.append(f'( 0 0 {pt} ) ( 0 1 {pt} ) ( 1 0 {pt} ) {ptex} [ 1 0 0 0 ] [ 0 -1 0 0 ] 0 1 1')
    for i in range(8):
        (x0,y0),(x1,y1)=pts[i],pts[(i+1)%8]
        dx,dy=x1-x0,y1-y0; L=math.hypot(dx,dy)
        fl.append(f'( {x0:.3f} {y0:.3f} {bot} ) ( {x0:.3f} {y0:.3f} {pt} ) ( {x1:.3f} {y1:.3f} {bot} ) {ptex} [ {dx/L:.4f} {dy/L:.4f} 0 0 ] [ 0 0 -1 0 ] 0 1 1')
    out+=['{']+fl+['}']
out.append('}')
out+=['{','"classname" "func_detail_illusionary"']+vis+['}']
R=max(ext[0],ext[1]); H=ext[2]
for k,(dx,dy,dz,l) in enumerate(((-0.8,-1.0,1.2,1.0),(1.0,0.6,0.7,0.7),(0,0,0.5,0.5))):
    out+=['{','"classname" "light"',f'"origin" "{dx*R:.0f} {dy*R:.0f} {dz*H+48:.0f}"',f'"light" "{int(max(R,H)*l*0.9)}"','"wait" "0.25"','}']
out+=['{','"classname" "info_player_start"',f'"origin" "0 {-R*1.6:.0f} 64"','}']
mp=f'{S}/out/{name}.map'; os.makedirs(f'{S}/out',exist_ok=True)
open(mp,'w').write('\n'.join(out)+'\n')
w=f'{S}/out/mj4m{m}.wad'
if not os.path.exists(w): os.symlink(f'{S}/mj/mj4m{m}.wad',w)
env=dict(os.environ,LD_LIBRARY_PATH=f'{S}/ericw')
r=subprocess.run([f'{S}/ericw/qbsp','-bsp2','-nopercent','-noskip','-nofill',mp],env=env,capture_output=True,text=True,cwd=f'{S}/out',timeout=600)
if r.returncode: print(r.stdout[-1500:]); sys.exit(1)
r=subprocess.run([f'{S}/ericw/light','-nopercent','-extra',mp[:-4]+'.bsp'],env=env,capture_output=True,text=True,cwd=f'{S}/out',timeout=900)
lit = r.returncode==0
print(f'{name}: {n} brushes, size {ext[0]:.0f} x {ext[1]:.0f} x {ext[2]:.0f}, light {"ok" if lit else "FAILED"}, textures {len(used)}')
