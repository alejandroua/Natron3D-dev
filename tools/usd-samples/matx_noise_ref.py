"""Pure-Python port of MaterialX mx_noise.glsl / mx_flake.glsl.

Used by the render parity tests (usd_uni_render_test.py, usd_proc_render_test.py)
as an independent reference for the exact Cycles MatXProcNode kernel. Mirrors
libraries/stdlib/genglsl/lib/mx_noise.glsl and mx_flake.glsl.
"""

import math

MAX32 = 0xffffffff
def _u(x): return x & MAX32
def rotl(x, k):
    x &= MAX32
    return ((x << k) | (x >> (32 - k))) & MAX32
def bjmix(a, b, c):
    a = _u(a - c); a ^= rotl(c, 4); c = _u(c + b)
    b = _u(b - a); b ^= rotl(a, 6); a = _u(a + c)
    c = _u(c - b); c ^= rotl(b, 8); b = _u(b + a)
    a = _u(a - c); a ^= rotl(c, 16); c = _u(c + b)
    b = _u(b - a); b ^= rotl(a, 19); a = _u(a + c)
    c = _u(c - b); c ^= rotl(b, 4); b = _u(b + a)
    return a & MAX32, b & MAX32, c & MAX32
def bjfinal(a, b, c):
    c ^= b; c = _u(c - rotl(b, 14))
    a ^= c; a = _u(a - rotl(c, 11))
    b ^= a; b = _u(b - rotl(a, 25))
    c ^= b; c = _u(c - rotl(b, 16))
    a ^= c; a = _u(a - rotl(c, 4))
    b ^= a; b = _u(b - rotl(a, 14))
    c ^= b; c = _u(c - rotl(b, 24))
    return c & MAX32
def hash_n(vals):
    n = len(vals)
    seed = _u(0xdeadbeef + (n << 2) + 13)
    if n == 1:
        return bjfinal(_u(seed + _u(vals[0])), seed, seed)
    a = b = c = seed
    a = _u(a + _u(vals[0])); b = _u(b + _u(vals[1]))
    if n >= 3: c = _u(c + _u(vals[2]))
    if n >= 4:
        a, b, c = bjmix(a, b, c)
        a = _u(a + _u(vals[3]))
    if n >= 5:
        b = _u(b + _u(vals[4]))
    return bjfinal(a, b, c)
def b01(bits): return float(bits) / float(0xffffffff)
def fade(t): return t*t*t*(t*(t*6.0-15.0)+10.0)
def grad2(h, x, y):
    h &= 7
    uu = x if h < 4 else y
    vv = 2.0 * (y if h < 4 else x)
    return (-uu if h & 1 else uu) + (-vv if h & 2 else vv)
def grad3(h, x, y, z):
    h &= 15
    uu = x if h < 8 else y
    vv = y if h < 4 else (x if h in (12, 14) else z)
    return (-uu if h & 1 else uu) + (-vv if h & 2 else vv)
def bilerp(v0, v1, v2, v3, s, t):
    s1 = 1.0 - s
    return (1.0 - t) * (v0*s1 + v1*s) + t * (v2*s1 + v3*s)
def trilerp(v0,v1,v2,v3,v4,v5,v6,v7,s,t,r):
    s1=1.0-s; t1=1.0-t; r1=1.0-r
    return (r1*(t1*(v0*s1+v1*s)+t*(v2*s1+v3*s)) +
            r*(t1*(v4*s1+v5*s)+t*(v6*s1+v7*s)))
def perlin2(px, py):
    X=math.floor(px); Y=math.floor(py); fx=px-X; fy=py-Y
    uu=fade(fx); vv=fade(fy)
    res=bilerp(
        grad2(hash_n([int(X),int(Y)]), fx, fy),
        grad2(hash_n([int(X)+1,int(Y)]), fx-1.0, fy),
        grad2(hash_n([int(X),int(Y)+1]), fx, fy-1.0),
        grad2(hash_n([int(X)+1,int(Y)+1]), fx-1.0, fy-1.0), uu, vv)
    return 0.6616*res
def perlin3(px, py, pz):
    X=math.floor(px); Y=math.floor(py); Z=math.floor(pz)
    fx=px-X; fy=py-Y; fz=pz-Z
    uu=fade(fx); vv=fade(fy); ww=fade(fz)
    res=trilerp(
        grad3(hash_n([int(X),int(Y),int(Z)]), fx, fy, fz),
        grad3(hash_n([int(X)+1,int(Y),int(Z)]), fx-1.0, fy, fz),
        grad3(hash_n([int(X),int(Y)+1,int(Z)]), fx, fy-1.0, fz),
        grad3(hash_n([int(X)+1,int(Y)+1,int(Z)]), fx-1.0, fy-1.0, fz),
        grad3(hash_n([int(X),int(Y),int(Z)+1]), fx, fy, fz-1.0),
        grad3(hash_n([int(X)+1,int(Y),int(Z)+1]), fx-1.0, fy, fz-1.0),
        grad3(hash_n([int(X),int(Y)+1,int(Z)+1]), fx, fy-1.0, fz-1.0),
        grad3(hash_n([int(X)+1,int(Y)+1,int(Z)+1]), fx-1.0, fy-1.0, fz-1.0),
        uu, vv, ww)
    return 0.9820*res
def cell_float2(px, py):
    return b01(hash_n([int(math.floor(px)), int(math.floor(py))]))
def cell_float3(px, py, pz):
    return b01(hash_n([int(math.floor(px)), int(math.floor(py)), int(math.floor(pz))]))
def cell_float4(px, py, pz, pw):
    return b01(hash_n([int(math.floor(px)), int(math.floor(py)), int(math.floor(pz)), int(math.floor(pw))]))
def cell_vec3_2(px, py):
    ix=int(math.floor(px)); iy=int(math.floor(py))
    return (b01(hash_n([ix, iy, 0])), b01(hash_n([ix, iy, 1])), b01(hash_n([ix, iy, 2])))
def cell_vec3_3(px, py, pz):
    ix=int(math.floor(px)); iy=int(math.floor(py)); iz=int(math.floor(pz))
    base=_u(0xdeadbeef + (4 << 2) + 13)
    a=b=c=base; a=_u(a+_u(ix)); b=_u(b+_u(iy)); c=_u(c+_u(iz))
    a,b,c=bjmix(a,b,c)
    return (b01(bjfinal(a,b,c)), b01(bjfinal(_u(a+1),b,c)), b01(bjfinal(_u(a+2),b,c)))
def cell_vec3_4(px, py, pz, pw):
    ix=int(math.floor(px)); iy=int(math.floor(py)); iz=int(math.floor(pz)); iw=int(math.floor(pw))
    base=_u(0xdeadbeef + (5 << 2) + 13)
    a=b=c=base; a=_u(a+_u(ix)); b=_u(b+_u(iy)); c=_u(c+_u(iz))
    a,b,c=bjmix(a,b,c); a=_u(a+_u(iw))
    return (b01(bjfinal(a,b,c)), b01(bjfinal(a,_u(b+1),c)), b01(bjfinal(a,_u(b+2),c)))
def fractal2(px,py,octs,lac,dim):
    res=0.0; amp=1.0
    for _ in range(octs):
        res += amp*perlin2(px,py); amp*=dim; px*=lac; py*=lac
    return res
def fractal3(px,py,pz,octs,lac,dim):
    res=0.0; amp=1.0
    for _ in range(octs):
        res += amp*perlin3(px,py,pz); amp*=dim; px*=lac; py*=lac; pz*=lac
    return res
def worley_cell_2d(x,y,xo,yo,jitter):
    tmp=cell_vec3_2(float(x+xo), float(y+yo))
    ox=(tmp[0]-0.5)*jitter+0.5; oy=(tmp[1]-0.5)*jitter+0.5
    return (float(x)+ox, float(y)+oy)
def worley_dist_2d(p, x,y,xo,yo,jitter,metric):
    cp=worley_cell_2d(x,y,xo,yo,jitter); dx=cp[0]-p[0]; dy=cp[1]-p[1]
    if metric==2: return abs(dx)+abs(dy)
    if metric==3: return max(abs(dx),abs(dy))
    return dx*dx+dy*dy
def worley2(p,jitter,style,metric):
    X=math.floor(p[0]); Y=math.floor(p[1]); lp=(p[0]-X,p[1]-Y)
    sq=1e6; minpos=(0.0,0.0)
    for x in range(-1,2):
        for y in range(-1,2):
            d=worley_dist_2d(lp,x,y,X,Y,jitter,metric)
            cp=worley_cell_2d(x,y,X,Y,jitter)
            cpr=(cp[0]-lp[0],cp[1]-lp[1])
            if d < sq:
                sq=d; minpos=cpr
    if style==1:
        return cell_float2(minpos[0]+p[0], minpos[1]+p[1])
    if metric==0: sq=math.sqrt(sq)
    return sq
def worley_cell_3d(x,y,z,xo,yo,zo,jitter):
    off=cell_vec3_3(float(x+xo),float(y+yo),float(z+zo))
    off=tuple((off[k]-0.5)*jitter+0.5 for k in range(3))
    return (x+off[0], y+off[1], z+off[2])
def worley_dist_3d(p,x,y,z,xo,yo,zo,jitter,metric):
    cp=worley_cell_3d(x,y,z,xo,yo,zo,jitter)
    d=(cp[0]-p[0],cp[1]-p[1],cp[2]-p[2])
    if metric==2: return abs(d[0])+abs(d[1])+abs(d[2])
    if metric==3: return max(abs(d[0]),abs(d[1]),abs(d[2]))
    return d[0]*d[0]+d[1]*d[1]+d[2]*d[2]
def worley3(p,jitter,style,metric):
    X=math.floor(p[0]); Y=math.floor(p[1]); Z=math.floor(p[2])
    lp=(p[0]-X,p[1]-Y,p[2]-Z); sq=1e6; minpos=(0.0,0.0,0.0)
    for x in range(-1,2):
        for y in range(-1,2):
            for z in range(-1,2):
                d=worley_dist_3d(lp,x,y,z,X,Y,Z,jitter,metric)
                cp=worley_cell_3d(x,y,z,X,Y,Z,jitter)
                cpr=(cp[0]-lp[0],cp[1]-lp[1],cp[2]-lp[2])
                if d < sq:
                    sq=d; minpos=cpr
    if style==1:
        return cell_float3(minpos[0]+p[0], minpos[1]+p[1], minpos[2]+p[2])
    if metric==0: sq=math.sqrt(sq)
    return sq
def rotate2d(p, amount):
    ang=math.radians(amount)
    c=math.cos(ang); s=math.sin(ang)
    return (c*p[0]-s*p[1], s*p[0]+c*p[1])
def rotate3d(p, amount, axis):
    ang=math.radians(amount)
    al=math.sqrt(sum(a*a for a in axis)); k=[a/al for a in axis]
    c=math.cos(ang); s=math.sin(ang)
    kxp=(k[1]*p[2]-k[2]*p[1], k[2]*p[0]-k[0]*p[2], k[0]*p[1]-k[1]*p[0])
    kd=(k[0]*p[0]+k[1]*p[1]+k[2]*p[2])
    return tuple(p[i]*c + kxp[i]*s + k[i]*kd*(1-c) for i in range(3))
def rotate_flake(p, i):
    theta=math.pi*2.0*i[0]; phi=math.pi*2.0*i[1]; z=i[2]*2.0
    r=math.sqrt(z); vx=math.sin(phi)*r; vy=math.cos(phi)*r; vz=math.sqrt(2.0-z)
    s_theta=math.sin(theta); c_theta=math.cos(theta)
    sx=vx*c_theta-vy*s_theta; sy=vx*s_theta+vy*c_theta
    return ((vx*sx-c_theta)*p[0]+(vy*sx+s_theta)*p[1]+(vz*sx)*p[2],
            (vx*sy-s_theta)*p[0]+(vy*sy-c_theta)*p[1]+(vz*sy)*p[2],
            (vx*vz)*p[0]+(vy*vz)*p[1]+(1.0-z)*p[2])
def flake_prob(x):
    xx=x*x
    num=-26.19771808*xx + 26.39663835*x
    den=85.53857017*xx*x - 102.35069432*xx - 101.42634862*x + 118.45082288
    return num/den if abs(den)>1e-9 else 0.0
def flake(size, roughness, coverage, position, normal, tangent, bitangent):
    prob=flake_prob(max(0.0,min(1.0,coverage)))
    fd=1.5/math.sqrt(3.0)
    P=tuple(position[k]/size for k in range(3))
    baseP=tuple(math.floor(P[k]) for k in range(3))
    priority=0.0; fcell=(0.0,0.0,0.0)
    for i in range(-1,2):
        for j in range(-1,2):
            for k in range(-1,2):
                cell=(baseP[0]+i, baseP[1]+j, baseP[2]+k)
                pp=(P[0]-cell[0]-0.5, P[1]-cell[1]-0.5, P[2]-cell[2]-0.5)
                if pp[0]*pp[0]+pp[1]*pp[1]+pp[2]*pp[2] >= fd*fd*3.0: continue
                if cell_float3(cell[0],cell[1],cell[2]) > prob: continue
                pri=cell_float4(cell[0],cell[1],cell[2],3.0)
                if pri < priority: continue
                rot=cell_vec3_3(cell[0],cell[1],cell[2])
                pp=rotate_flake(pp, rot)
                if abs(pp[0])<=fd and abs(pp[1])<=fd and abs(pp[2])<=fd:
                    priority=pri; fcell=cell
    if priority <= 0.0:
        return 0, 0.0, 0.0, normal
    fn=cell_vec3_4(fcell[0],fcell[1],fcell[2],2.0)
    xi0,xi1,rnd=fn[0],fn[1],fn[2]
    fid=int(rnd*16777215.0)
    phi=math.pi*2.0*xi0
    tan_theta=roughness*roughness*math.sqrt(max(0.0,min(1.0,xi1)))/math.sqrt(max(1e-20,1.0-xi1))
    sin_theta=tan_theta/math.sqrt(1.0+tan_theta*tan_theta)
    cos_theta=math.sqrt(max(0.0,1.0-sin_theta*sin_theta))
    nrm=tuple(tangent[k]*(math.cos(phi)*sin_theta)+bitangent[k]*(math.sin(phi)*sin_theta)+normal[k]*cos_theta for k in range(3))
    ln=math.sqrt(sum(v*v for v in nrm))
    if ln>1e-20: nrm=tuple(v/ln for v in nrm)
    return fid, rnd, priority, nrm


def srgb8(v):
    """Linear float -> 8-bit sRGB (what the Cycles PNG writer emits)."""
    v = max(0.0, min(1.0, v))
    if v <= 0.0031308:
        s = 12.92 * v
    else:
        s = 1.055 * (v ** (1.0 / 2.4)) - 0.055
    return s * 255.0