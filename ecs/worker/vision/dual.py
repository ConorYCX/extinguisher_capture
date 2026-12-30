"""Fit a finite shaft by independent bright-ridge and paired-edge votes."""
import cv2
import numpy as np

def difference(a,b):
    """Acute angle between undirected axes in image coordinates."""
    return abs((a-b+90)%180-90)

def search(crop, radial=None):
    h,w=crop.shape[:2]
    diag=np.hypot(h,w)
    # Normal and tangent coordinates, sampled at a scale relative to the needle box.
    angles=np.arange(0,180,2,dtype=np.float32)
    radians=np.radians(angles)
    u,v=np.cos(radians),np.sin(radians)
    lengths=np.minimum(w/np.maximum(abs(u),.001),h/np.maximum(abs(v),.001))/diag
    keep=lengths>=.68
    angles=angles[keep];u=u[keep,None,None];v=v[keep,None,None]
    along=np.linspace(-.42,.42,27,dtype=np.float32)[None,None,:]
    across=np.arange(-12,13,dtype=np.float32)[None,:,None]*.021
    x=(w-1)/2+(u*along-v*across)*float(diag)
    y=(h-1)/2+(v*along+u*across)*float(diag)
    frame=cv2.GaussianBlur(crop,(0,0),max(.85,.010*diag))
    b,g,r=cv2.split(cv2.remap(frame,x.reshape(-1,27),y.reshape(-1,27),cv2.INTER_LINEAR,borderMode=cv2.BORDER_REPLICATE).astype(np.float32))
    # Gold and white metal can have quite different luminance under glare.
    lum=(.55*g+.33*r+.12*b).reshape(x.shape)
    gold=(np.minimum(r,g)-b).reshape(x.shape)
    inside=(x>=0)&(x<w)&(y>=0)&(y<h)
    center=slice(7,18)
    mask=inside[:,center]
    def side(a,k):
        return a[:,7+k:18+k]
    scale=max(6.,float(np.std(lum))*.36)
    ridge=lum+1.5*gold
    def evidence(k):
        l=side(ridge,0)-side(ridge,-k)
        r=side(ridge,0)-side(ridge,k)
        bright=np.minimum(l,r)*.7+np.maximum(l,r)*.3
        return np.tanh(bright/scale)
    br=np.maximum(evidence(4),evidence(6))
    def edges(k):
        # Two boundaries with a contrast change in opposite directions.
        a=side(lum,-k+1)-side(lum,-k-1)
        b=side(lum,k-1)-side(lum,k+1)
        c=side(gold,-k+1)-side(gold,-k-1)
        d=side(gold,k-1)-side(gold,k+1)
        return np.tanh((np.sqrt(np.maximum(0,a*b+2*c*d))+.12*(a+b+c+d))/scale)
    ed=np.maximum.reduce([edges(k) for k in (2,3,4)])
    # A long consistent signal has more support than a crossing or a local reflection.
    center_weight=np.exp(-.025*np.arange(-5,6)**2)
    prior=np.minimum(1.,lengths[keep]/.96)[:,None]*center_weight
    def vote(a):
        return ((a*mask).mean(axis=2)-.3*(1-mask.mean(axis=2)))*prior
    bv=vote(br);ev=vote(ed)
    joint=.52*bv+.48*ev
    if radial is not None:
        # A reliable ring center may resolve competing edge directions, but
        # cannot create a line with no shaft pixels supporting it.
        error=np.abs((angles-radial+90)%180-90)
        joint=joint*(.52+.48*np.exp(-.5*(error[:,None]/11)**2))
    def peak(v):
        return np.unravel_index(v.argmax(),v.shape)
    bi,bj=peak(bv);ei,ej=peak(ev);i,j=peak(joint)
    other=abs((angles-angles[i]+90)%180-90)>18
    gap=float(joint[i,j]-joint[other].max()) if other.any() else 1.
    valid=mask[i,j] & ((ed[i,j]>.32)|(br[i,j]>.28))
    # Discard isolated highlights and stop one sample inside the supported span.
    steady=np.convolve(valid.astype(int),np.ones(3,dtype=int),'same')==3
    ids=np.flatnonzero(steady)
    if len(ids)<8:return None
    coords=np.column_stack((x[i,7+j,ids],y[i,7+j,ids]))
    return dict(score=float(joint[i,j]),gap=gap,ridge_deg=float(angles[bi]),edge_deg=float(angles[ei]),
                ridge_vote=float(bv[bi,bj]),edge_vote=float(ev[ei,ej]),support=len(ids),angle=float(angles[i]),
                line=coords[[0,-1]].tolist())

def fit_dual(image,box,settings,debug=False):
    h,w=image.shape[:2]
    x,y,X,Y=np.clip(np.rint(box).astype(int),0,[w,h,w,h]).tolist()
    bad=dict(success=False,reason='needle_line_weak',angle=None,line=None,bbox=[x,y,X-x,Y-y],metrics={})
    if min(X-x,Y-y)<10:return bad
    patch=image[y:Y,x:X]
    # Strong uncorrelated texture can imitate both sides of a shaft.
    gray=cv2.cvtColor(patch,cv2.COLOR_BGR2GRAY)
    noise=float(np.median(np.abs(cv2.Laplacian(gray,cv2.CV_32F))))
    if noise>40:
        return dict(bad,reason='needle_direction_ambiguous',metrics={'high_frequency_noise':noise})
    z=search(patch)
    if z is None:return bad
    delta=difference(z['ridge_deg'],z['edge_deg'])
    if delta>14 or z['score']<.65 or z['gap']<.1:
        from .paired import enhance_patch
        enhanced=enhance_patch(patch)
        radial,strength,ratio=hub(image,[x,y,X-x,Y-y])
        reliable=strength>=30 and ratio>=1.45
        hint=radial if reliable else None
        base=search(patch,hint) if reliable else z
        retry=search(enhanced,hint)
        if base is None:return bad
        z=base
        stable=retry and difference(z['angle'],retry['angle'])<=10
        backed=reliable and difference(z['angle'],radial)<=12
        z.update(enhanced_deg=retry['angle'] if retry else None,radial_deg=hint,
                 radial_strength=strength,radial_ratio=ratio)
        if not backed and (z['gap']<.015 or (delta>24 and z['gap']<.05)):
            return dict(bad,reason='needle_direction_ambiguous',metrics=z)
        if not backed and (delta>24 or z['gap']<.045) and not stable:
            return dict(bad,reason='needle_direction_ambiguous',metrics=z)
        if delta>24 and not backed and not any(difference(z['angle'],z[k])<=10 for k in ['ridge_deg','edge_deg']):
            return dict(bad,reason='needle_direction_ambiguous',metrics=z)

    ends=np.asarray(z.pop('line'))+[x,y]
    angle=z.pop('angle')
    span=float(np.linalg.norm(ends[1]-ends[0]))
    metrics=dict(method='dual_shaft',span_pixels=span,axis_difference_deg=delta,**z)
    if debug:bad['debug']=dict(crop=patch)
    bad.update(metrics=metrics)
    if z['score']<.40 or z['edge_vote']<.30 or span<.40*np.hypot(X-x,Y-y):return bad
    return dict(bad,success=True,reason='needle_line_fitted',angle=angle,line=ends.tolist())


def hub(image,box):
    x,y,w,h=box
    scale=float(56/np.hypot(w,h))
    # Accumulate votes for a common center from gradients on concentric dial rings.
    R=165
    mat=np.float32([[scale,0,R-scale*(x+w*.5)],[0,scale,R-scale*(y+h*.5)]])
    patch=cv2.warpAffine(image,mat,(2*R,2*R),flags=cv2.INTER_LINEAR,borderMode=cv2.BORDER_REPLICATE)
    gray=cv2.GaussianBlur(cv2.cvtColor(patch,cv2.COLOR_BGR2GRAY),(5,5),1.05)
    gx=cv2.Sobel(gray,cv2.CV_32F,1,0)
    gy=cv2.Sobel(gray,cv2.CV_32F,0,1)
    power=cv2.magnitude(gx,gy)
    idx=np.argpartition(power.ravel(),-5200)[-5200:]
    yy,xx=np.unravel_index(idx,power.shape)
    strength=power[yy,xx]
    radii=np.r_[-109:-4:3,5:110:3].astype(np.float32)
    norm=radii[None,:]/np.maximum(strength[:,None],1.)
    tx=np.rint(xx[:,None]+gx[yy,xx,None]*norm).astype(np.int32)
    ty=np.rint(yy[:,None]+gy[yy,xx,None]*norm).astype(np.int32)
    inside=(tx>=0)&(tx<2*R)&(ty>=0)&(ty<2*R)
    votes=np.bincount(ty[inside]*2*R+tx[inside],minlength=4*R*R).reshape(2*R,2*R).astype(np.float32)
    votes=cv2.GaussianBlur(votes,(25,25),3.8)
    Y,X=np.ogrid[-R:R,-R:R]
    dist=(X*X+Y*Y)
    votes[(dist<37**2)|(dist>138**2)]=0
    j,i=np.unravel_index(votes.argmax(),votes.shape)
    score=float(votes[j,i])
    votes[(X+R-i)**2+(Y+R-j)**2<25**2]=0
    return float(np.degrees(np.arctan2(j-R,i-R))%180),score,score/max(.1,float(votes.max()))
