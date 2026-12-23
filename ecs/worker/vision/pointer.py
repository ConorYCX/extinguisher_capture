"""Fit an undirected needle axis using only the predicted needle box edges."""
import math
import cv2
import numpy as np


def fit_edges(image,box,settings,debug=False):
    h,w=image.shape[:2]
    x1,y1,x2,y2=np.rint(box).astype(int)
    x1,y1=int(max(0,x1)),int(max(0,y1));x2,y2=int(min(w,x2)),int(min(h,y2))
    result={'success':False,'reason':'needle_edges_missing','angle':None,'line':None,
            'bbox':[x1,y1,x2-x1,y2-y1],'metrics':{}}
    if min(x2-x1,y2-y1)<6:return result
    crop=image[y1:y2,x1:x2]
    gray=cv2.cvtColor(crop,cv2.COLOR_BGR2GRAY)
    lo,hi=np.percentile(gray,[2,98])
    if hi-lo>8:gray=np.clip((gray.astype(float)-lo)*255/(hi-lo),0,255).astype(np.uint8)
    edges=cv2.Canny(cv2.GaussianBlur(gray,(3,3),0),settings['canny_low'],settings['canny_high'],L2gradient=True)
    edges[:2]=edges[-2:]=0;edges[:,:2]=edges[:,-2:]=0
    yy,xx=np.nonzero(edges);points=np.column_stack([xx,yy]).astype(float)
    if debug:result['debug']={'edges':edges,'crop':crop}
    if len(points)<settings['minimum_edge_points']:return result
    diagonal=math.hypot(x2-x1,y2-y1)
    tolerance=max(1.5,diagonal*.015)
    box_center=np.array([(x2-x1)/2,(y2-y1)/2])
    rng=np.random.default_rng(704)
    proposals=[]
    fitted=cv2.fitLine(points.astype(np.float32),cv2.DIST_HUBER,0,.01,.01).reshape(4)
    proposals.append((fitted[2:].astype(float),fitted[:2].astype(float)))
    for _ in range(settings['ransac_trials']):
        a,b=points[rng.choice(len(points),2,replace=False)];delta=b-a;norm=np.linalg.norm(delta)
        if norm>max(6,diagonal*.2):proposals.append((a,delta/norm))
    best=None
    for anchor,direction in proposals:
        normal=np.array([-direction[1],direction[0]])
        distance=abs((points-anchor)@normal);inliers=distance<=tolerance
        if inliers.sum()<settings['minimum_edge_points']:continue
        axial=(points[inliers]-anchor)@direction
        span=float(np.percentile(axial,97)-np.percentile(axial,3))
        center_distance=float(abs((box_center-anchor)@normal))
        if span<diagonal*settings['minimum_span_fraction']:continue
        consensus=span*math.sqrt(float(inliers.mean()))/(1+center_distance/max(3,min(crop.shape[:2])*.3))
        if best is None or consensus>best[0]:best=(consensus,anchor,direction)
    if best is None:result['reason']='needle_line_weak';return result
    _,anchor,direction=best;normal=np.array([-direction[1],direction[0]])
    # A long, clean two-sided shaft is best centered by its whole edge cloud.
    # A consensus on a diagonal end cap must not tilt an otherwise straight shaft.
    whole=cv2.fitLine(points.astype(np.float32),cv2.DIST_L2,0,.005,.005).reshape(4)
    eigen_whole=np.linalg.eigvalsh(np.cov(points.T))
    whole_direction=whole[:2].astype(float)
    if (eigen_whole[-1]/max(eigen_whole[0],1e-6)>12
            and abs(float(whole_direction@direction))>math.cos(math.radians(8))):
        direction=whole_direction;anchor=whole[2:].astype(float)
        normal=np.array([-direction[1],direction[0]])
    # Include the two near-parallel shaft borders without importing nearby text.
    band=max(tolerance,min(crop.shape[:2])*.18)
    selected=abs((points-anchor)@normal)<=band
    f=cv2.fitLine(points[selected].astype(np.float32),cv2.DIST_HUBER,0,.005,.005).reshape(4)
    direction=f[:2].astype(float);direction/=np.linalg.norm(direction);anchor=f[2:].astype(float)
    normal=np.array([-direction[1],direction[0]])
    inliers=abs((points-anchor)@normal)<=band
    support=points[inliers];projections=(support-anchor)@direction
    low,high=np.percentile(projections,[3,97]);span=float(high-low)
    ratio=float(inliers.mean());eigen=np.linalg.eigvalsh(np.cov(support.T))
    linearity=float(eigen[-1]/max(eigen[0],1e-6))
    ends=np.stack([anchor+low*direction,anchor+high*direction])+[x1,y1]
    delta=ends[1]-ends[0];enter,leave=0.,1.
    for axis,minimum,maximum in [(0,x1,x2-1),(1,y1,y2-1)]:
        if abs(delta[axis])<1e-9:continue
        a,b=sorted([(minimum-ends[0,axis])/delta[axis],(maximum-ends[0,axis])/delta[axis]])
        enter=max(enter,a);leave=min(leave,b)
    if enter>=leave:result['reason']='needle_line_weak';return result
    ends=np.stack([ends[0]+enter*delta,ends[0]+leave*delta])
    angle=math.degrees(math.atan2(direction[1],direction[0]))%180
    result['metrics']={'span_pixels':span,'span_fraction':span/diagonal,'inlier_ratio':ratio,
                       'linearity':linearity,'method':'box_only_robust_canny_axis'}
    if ratio<settings['minimum_inlier_ratio'] or span<diagonal*settings['minimum_span_fraction'] or linearity<settings['minimum_linearity']:
        result['reason']='needle_line_weak';return result
    result.update(success=True,reason='needle_line_fitted',line=ends.tolist(),angle=angle)
    if debug:
        selected_mask=np.zeros(edges.shape,np.uint8)
        local=points[inliers].astype(int);selected_mask[local[:,1],local[:,0]]=255
        result['debug']['inlier_mask']=selected_mask
    return result


def fit_pointer(image,box,settings,debug=False):
    if not settings.get('prefer_bright_ridge',False):return fit_edges(image,box,settings,debug)
    h,w=image.shape[:2];x1,y1,x2,y2=np.rint(box).astype(int)
    x1,x2=int(np.clip(x1,0,w)),int(np.clip(x2,0,w));y1,y2=int(np.clip(y1,0,h)),int(np.clip(y2,0,h))
    crop=image[y1:y2,x1:x2]
    if min(crop.shape[:2])<8 or max(crop.shape[:2])/min(crop.shape[:2])<1.35:
        return fit_edges(image,box,settings,debug)
    gray=cv2.cvtColor(crop,cv2.COLOR_BGR2GRAY).astype(np.float32)
    transpose=gray.shape[0]>gray.shape[1]
    if transpose:gray=gray.T.copy()
    short,long=gray.shape
    smooth=cv2.GaussianBlur(gray,(3,3),0)
    background=cv2.GaussianBlur(smooth,(1,0),sigmaX=0,sigmaY=max(2,short*.23))
    contrast=smooth-background
    contrast[:2]=contrast[-2:]=-1e6
    xx=np.arange(2,long-2);yy=contrast[:,xx].argmax(axis=0)
    strength=contrast[yy,xx]
    keep=(xx>=long*.12)&(xx<=long*.88)&(strength>=max(2.,float(np.median(strength))*.25))
    if keep.sum()<8:return fit_edges(image,box,settings,debug)
    points=np.column_stack([xx,yy]).astype(np.float32)
    fit=cv2.fitLine(points[keep],cv2.DIST_L1,0,.01,.01).reshape(4)
    direction=fit[:2].astype(float);anchor=fit[2:].astype(float)
    normal=np.array([-direction[1],direction[0]])
    distance=abs((points-anchor)@normal)
    supported=(distance<=max(2,short*.12))&(strength>=max(2.,float(np.median(strength))*.25))
    if supported.sum()<8:return fit_edges(image,box,settings,debug)
    support=points[supported]
    fit=cv2.fitLine(support,cv2.DIST_HUBER,0,.01,.01).reshape(4)
    direction=fit[:2].astype(float);anchor=fit[2:].astype(float)
    normal=np.array([-direction[1],direction[0]])
    projected=(support-anchor)@direction;lo,hi=np.percentile(projected,[3,97]);span=float(hi-lo)
    center_offset=abs(float((np.array([long/2,short/2])-anchor)@normal))
    if span<long*.35 or center_offset>short*.42 or abs(direction[0])<.5:
        return fit_edges(image,box,settings,debug)
    local=np.stack([anchor+lo*direction,anchor+hi*direction])
    local[:,0]=np.clip(local[:,0],0,long-1);local[:,1]=np.clip(local[:,1],0,short-1)
    if transpose:local=local[:,::-1]
    ends=local+[x1,y1];delta=ends[1]-ends[0]
    # This is a measured ridge, rather than a line constructed from bbox corners.
    result={'success':True,'reason':'needle_line_fitted','line':ends.tolist(),
            'bbox':[x1,y1,x2-x1,y2-y1],'angle':math.degrees(math.atan2(delta[1],delta[0]))%180,
            'metrics':{'method':'box_only_bright_shaft_ridge','span_pixels':span,
                       'span_fraction':span/math.hypot(x2-x1,y2-y1),
                       'ridge_column_support':float(supported.mean()),'ridge_median_contrast':float(np.median(strength[supported])),
                       'center_offset_pixels':center_offset}}
    if debug:
        mask=np.zeros_like(gray,np.uint8);p=support.astype(int);mask[p[:,1],p[:,0]]=255
        if transpose:mask=mask.T.copy()
        result['debug']={'crop':crop,'ridge_mask':mask}
    return result

def suppress_nested_needles(rows,minimum_overlap=.65):
    """Nested predictions describe the same shaft; retain the highest confidence."""
    kept=[]
    for row in sorted(rows,key=lambda r:r['confidence'],reverse=True):
        a=np.asarray(row['xyxy'],float);duplicate=False
        for previous in kept:
            b=np.asarray(previous['xyxy'],float)
            intersection=np.maximum(0,np.minimum(a[2:],b[2:])-np.maximum(a[:2],b[:2])).prod()
            smaller=min(np.maximum(0,a[2:]-a[:2]).prod(),np.maximum(0,b[2:]-b[:2]).prod())
            if smaller>0 and intersection/smaller>=minimum_overlap:duplicate=True;break
        if not duplicate:kept.append(row)
    return kept

def fit_mask_axis(image,polygon,debug=False):
    """Finite PCA axis of a predicted filled needle mask; no Canny gate."""
    h,w=image.shape[:2];p=np.asarray(polygon,float)
    failure={'success':False,'reason':'needle_mask_unusable','angle':None,'line':None,'bbox':None,'metrics':{}}
    if p.ndim!=2 or p.shape[1]!=2 or len(p)<3 or not np.isfinite(p).all():return failure
    p[:,0]=np.clip(p[:,0],0,w-1);p[:,1]=np.clip(p[:,1],0,h-1)
    lo=np.floor(p.min(0)).astype(int);hi=np.ceil(p.max(0)).astype(int)+1
    shape=(int(hi[1]-lo[1]),int(hi[0]-lo[0]))
    if min(shape)<2:return failure
    mask=np.zeros(shape,np.uint8);cv2.fillPoly(mask,[np.rint(p-lo).astype(np.int32)],255)
    yy,xx=np.nonzero(mask);points=np.column_stack([xx,yy]).astype(np.float32)
    if len(points)<8:return failure
    vx,vy,cx,cy=cv2.fitLine(points,cv2.DIST_L2,0,.01,.01).reshape(4)
    direction=np.array([vx,vy]);anchor=np.array([cx,cy]);t=(points-anchor)@direction
    low,high=np.percentile(t,[2,98]);ends=np.stack([anchor+low*direction,anchor+high*direction])+lo
    delta=ends[1]-ends[0];length=float(np.linalg.norm(delta))
    if length<4:return failure
    result={'success':True,'reason':'needle_line_fitted','angle':math.degrees(math.atan2(delta[1],delta[0]))%180,
            'line':ends.tolist(),'bbox':[int(lo[0]),int(lo[1]),int(hi[0]-lo[0]),int(hi[1]-lo[1])],
            'metrics':{'method':'predicted_needle_mask_pca_axis','mask_pixels':len(points),'span_pixels':length},
            'mask_polygon':p.tolist()}
    if debug:result['debug']={'crop':image[lo[1]:hi[1],lo[0]:hi[0]],'segmentation_mask':mask}
    return result
