# parse a Valve220/standard .map into entities [(keys(list of (k,v)), brushes[list of face lines])], compute brush vertices
import re,itertools,numpy as np
FACE=re.compile(r'^\( *([-\d.e]+) +([-\d.e]+) +([-\d.e]+) *\) *\( *([-\d.e]+) +([-\d.e]+) +([-\d.e]+) *\) *\( *([-\d.e]+) +([-\d.e]+) +([-\d.e]+) *\) +(\S+)')
KV=re.compile(r'^"([^"]*)"\s+"([^"]*)"')
def parse(path):
    ents=[]; depth=0
    for line in open(path,encoding='latin1'):
        s=line.strip()
        if s=='{':
            depth+=1
            if depth==1: ents.append(([],[]))
            else: ents[-1][1].append([])
        elif s=='}': depth-=1
        elif depth==1:
            m=KV.match(s)
            if m: ents[-1][0].append((m.group(1),m.group(2)))
        elif depth==2 and s.startswith('('): ents[-1][1][-1].append(s)
    return ents
def planes(faces):
    out=[]
    for f in faces:
        m=FACE.match(f); v=np.array([float(m.group(i)) for i in range(1,10)]).reshape(3,3)
        n=np.cross(v[2]-v[0],v[1]-v[0]); l=np.linalg.norm(n)
        if l==0: continue
        n/=l; out.append((n,np.dot(n,v[0]),m.group(10)))
    return out
def verts(faces):
    P=planes(faces)
    if len(P)<4: return np.zeros((0,3))
    N=np.array([p[0] for p in P]); D=np.array([p[1] for p in P])
    idx=np.array(list(itertools.combinations(range(len(P)),3)))
    A=N[idx]; b=D[idx]
    det=np.linalg.det(A); ok=np.abs(det)>1e-6
    x=np.linalg.solve(A[ok],b[ok][...,None])[...,0]
    inside=(x@N.T-D<=0.05).all(1)
    return x[inside]
def keys(e): return dict(e[0])

def fmt(v):
    r=round(v,3)
    return ('%d'%r) if r==int(r) else ('%.3f'%r).rstrip('0')
def rebuild(faces, shift=(0,0,0), texmap=None, scale=1.0):
    """Rewrites a brush's faces with plane points taken from its own vertices (well conditioned),
    optionally moved by shift (world-aligned Valve220 offsets corrected) and with textures renamed.
    Returns None for a degenerate brush."""
    P=planes(faces); V=verts(faces)
    if len(V)<4 or np.abs(V).max()>60000: return None
    out=[]; sh=np.array(shift,float)
    for (n,d,tex),line in zip(P,[f for f in faces if FACE.match(f)]):
        on=V[np.abs(V@n-d)<0.05]
        if len(on)<3: continue
        # three spread points: farthest pair, then farthest from their line
        c=on.mean(0); a=on[np.argmax(np.linalg.norm(on-c,axis=1))]; b=on[np.argmax(np.linalg.norm(on-a,axis=1))]
        ab=b-a; dist=np.linalg.norm(np.cross(on-a,ab),axis=1); cpt=on[np.argmax(dist)]
        if dist.max()<1e-3: continue
        p0,p1,p2=a,b,cpt
        # quake: normal = (p0-p1)x(p2-p1) must point out (along n)
        if np.dot(np.cross(p0-p1,p2-p1),n)<0: p1,p2=p2,p1
        rest=line.split(') ',3)[3]  # "tex [ ux uy uz uo ] [ vx vy vz vo ] rot sx sy"
        parts=rest.split()
        name=parts[0]
        if texmap and name.lower() in texmap: name=texmap[name.lower()]
        try:
            u=[float(x) for x in parts[2:6]]; v=[float(x) for x in parts[8:12]]; rot,sx,sy=parts[13],float(parts[14]),float(parts[15])
            sx*=scale; sy*=scale
            u[3]-=np.dot(sh,u[:3])/sx; v[3]-=np.dot(sh,v[:3])/sy
            tail=f'{name} [ {" ".join(fmt(x) for x in u)} ] [ {" ".join(fmt(x) for x in v)} ] {rot} {fmt(sx)} {fmt(sy)}'
        except (ValueError,IndexError):
            tail=' '.join([name]+parts[1:])
        q=[np.round(p*scale+sh,3) for p in (p0,p1,p2)]
        nn=np.cross(q[0]-q[1],q[2]-q[1]); ln=np.linalg.norm(nn)
        if ln<0.02 or np.dot(nn/ln,n)<0.995: return None
        out.append(' '.join('( %s %s %s )'%tuple(fmt(x) for x in p) for p in q)+' '+tail)
    return out if len(out)>=4 else None
