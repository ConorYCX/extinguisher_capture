"""Finite needle-segment / green rectangle geometry, without dial center."""
import numpy as np

def segment_box_interval(line,box):
    """Liang-Barsky clipping of the finite segment, not its infinite axis."""
    ends=np.asarray(line,dtype=float);box=np.asarray(box,dtype=float)
    if ends.shape!=(2,2) or box.shape!=(4,) or not np.isfinite(ends).all() or not np.isfinite(box).all():
        raise ValueError('Non-finite or malformed geometry')
    if np.any(box[2:]<=box[:2]):return None
    delta=ends[1]-ends[0];lo,hi=0.,1.
    for k in [0,1]:
        if abs(delta[k])<1e-10:
            if not box[k]<=ends[0,k]<=box[k+2]:return None
        else:
            a,b=sorted([(box[k]-ends[0,k])/delta[k],(box[k+2]-ends[0,k])/delta[k]])
            lo=max(lo,a);hi=min(hi,b)
            if hi<lo:return None
    return lo,hi

def decide_box(line,box,*,extension_fraction=.20,boundary_fraction=.06,minimum_boundary_pixels=4.,minimum_intersection_pixels=4.):
    """Test the requested rectangle approximation, explicitly retaining ambiguity."""
    ends=np.asarray(line,float);delta=ends[1]-ends[0];length=float(np.linalg.norm(delta))
    box=np.asarray(box,float);size=box[2:]-box[:2]
    if length<1e-6:return 'review','needle_too_short_for_box_comparison',{}
    margin=max(minimum_boundary_pixels,float(size.min())*boundary_fraction)
    inner=box+np.array([margin,margin,-margin,-margin])
    extended=np.stack([ends[0]-extension_fraction*delta,ends[1]+extension_fraction*delta])
    hits=segment_box_interval(extended,inner)
    details={'green_rectangle_xyxy':box.tolist(),'boundary_margin_pixels':margin,
             'extension_fraction':extension_fraction,'assumption':'yolo_rectangle_approximates_green_area_not_pixel_segmentation'}
    if hits:
        entry,exit=hits;extdelta=extended[1]-extended[0]
        overlap=float((exit-entry)*np.linalg.norm(extdelta))
        details.update(intersection_length_pixels=overlap,intersection=(extended[0]+(entry+exit)/2*extdelta).tolist())
        if overlap>=minimum_intersection_pixels:return 'normal','needle_in_green_box',details
    outer=box+np.array([-margin,-margin,margin,margin])
    if segment_box_interval(extended,outer) is not None:
        return 'review','needle_near_green_box_boundary',details
    far=np.stack([ends[0]-2*delta,ends[1]+2*delta])
    if length<np.linalg.norm(size)*.25 or segment_box_interval(far,box) is not None:
        return 'review','needle_too_short_for_box_comparison',details
    return 'abnormal','needle_outside_green_box',details
