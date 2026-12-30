"""First-route full-frame detection. Reuse raw predictions within a photo only."""
from pathlib import Path
import hashlib,json
import cv2,numpy as np
from .reader import GaugeReader
from .pointer import suppress_nested_needles

RETRY = {'yolo_green_not_found','needle_yolo_not_found','needle_edges_missing','needle_line_weak'}

def boxes(pred,key,threshold):
    return [dict(name=key,confidence=s,xyxy=[x,y,X,Y],class_id=int(c))
            for x,y,X,Y,s,c in pred['boxes'] if pred['names'][int(c)]==key and s>=threshold
            and x<X and y<Y and np.isfinite([x,y,X,Y,s]).all()]

class Paired(GaugeReader):
    def _predict_green(self,image):
        return self.regions

    def _predict_needle(self,image):
        return self.candidates

    def pair(self,im,g,n,green=.45,needle=.50,ridge=False,dedup=False):
        self.config['detector']['confidence']=green
        self.config['needle']['confidence']=needle
        self.regions=boxes(g,'green',green)
        if dedup:self.regions=suppress_nested_needles(self.regions,.90)
        self.candidates=boxes(n,'needle',needle)
        out=super().read(im)
        if not ridge or getattr(self,'dual_fit',False):return out
        from .geometry import decide_box
        if out.reason!='needle_line_weak' or len(self.candidates)!=1:return out
        row=self.candidates[0]
        if min(out.yolo_confidence,row['confidence'])<.65:return out
        x,y,X,Y=np.rint(row['xyxy']).astype(int).tolist()
        if min(X-x,Y-y)<12 or x<0 or y<0:return out
        gray=cv2.cvtColor(im[y:Y,x:X],cv2.COLOR_BGR2GRAY)
        med,bright=np.percentile(gray,[50,90])
        if bright-med<40:return out
        pts=np.column_stack(np.where(gray>=bright))[:,::-1].astype(float)
        eig,vec=np.linalg.eigh(np.cov(pts.T))
        linearity=float(eig[1]/max(eig[0],1e-5))
        if linearity<12:return out
        origin=pts.mean(0);axis=vec[:,1]
        center=np.array([X-x,Y-y])/2
        if abs((center-origin)@vec[:,0])>.1*min(X-x,Y-y):return out
        lo,hi=np.percentile((pts-origin)@axis,[5,95])
        if hi-lo<.4*np.hypot(X-x,Y-y):return out
        ends=origin+[x,y]+np.outer([lo,hi],axis)
        if (ends<[x,y]).any() or (ends>[X,Y]).any():return out
        a,b,w,h=out.green_bbox
        state,reason,details=decide_box(ends,[a,b,a+w,b+h],**self.config['decision'])
        info=out.measurement_details
        info.update(needle_valid=True,decision=details,needle_fit_metrics=dict(
            method='bright_pca_retry',linearity=linearity,span_pixels=float(hi-lo)))
        return self._finish(reason,classification=state,measurement_details=info,
            confidence=min(out.yolo_confidence,row['confidence']),green_bbox=out.green_bbox,
            yolo_confidence=out.yolo_confidence,needle_bbox=[x,y,X-x,Y-y],
            needle_confidence=row['confidence'],needle_line=ends.tolist(),
            needle_angle=float(np.degrees(np.arctan2(axis[1],axis[0]))%180),
            zone={'normal':'green','abnormal':'outside_green'}.get(state))


def red_support(image,line,interval,margin):
    """Look for red on the measured shaft's sides. This cue can only veto automatic normal."""
    if image is None or interval is None:return False
    axis=np.asarray(line,float)
    ends=np.rint(axis[0]+np.outer(interval,axis[1]-axis[0])).astype(int)
    radius=int(np.ceil(margin))+2
    lo=np.maximum(ends.min(0)-radius,0)
    hi=np.minimum(ends.max(0)+radius+1,image.shape[1::-1])
    if min(hi-lo)<6:return False
    crop=image[lo[1]:hi[1],lo[0]:hi[0]]
    mask=np.zeros(crop.shape[:2],np.uint8)
    cv2.line(mask,tuple(ends[0]-lo),tuple(ends[1]-lo),1,round(2*margin))
    pixels=crop[mask>0]
    if len(pixels)<64:return False
    b,g,r=pixels.astype(np.float32).T
    red=np.mean((r>=1.2*g)&(r>=1.15*b)&(r-g>=10))
    green=np.mean((g>1.1*r)&(g-r>8))
    return bool(red>=.15 and red>=2*green)

def guard_red(reader,result,pred,image=None):
    """Corroborate an off-green shaft against the interior of one well localized red zone."""
    from .geometry import segment_box_interval
    from .reasons import explain
    if result.reason not in ('needle_near_green_box_boundary','needle_too_short_for_box_comparison','needle_in_green_box'):return result
    if min(result.needle_confidence,result.yolo_confidence)<.55 or not result.needle_line:return result
    red=suppress_nested_needles(boxes(pred,'red',.65),.9)
    # A secondary color may veto a normal decision with additional pixel support.
    # It never lowers the minimum confidence for an automatic abnormal decision.
    if not red and result.classification=='normal' and image is not None:
        red=suppress_nested_needles(boxes(pred,'red',.45),.9)
    if len(red)!=1:return result
    a=np.array(red[0]['xyxy'],float)
    x,y,w,h=result.green_bbox
    size=a[2:]-a[:2]
    if min(size)<12 or not .25<=np.prod(size)/(w*h)<=4:return result
    margin=max(4.,min(size)*.06)
    def fraction(rect):
        hit=segment_box_interval(result.needle_line,rect)
        return max(0.,hit[1]-hit[0]) if hit else 0.
    inset=a+[margin,margin,-margin,-margin]
    inside_red=fraction(inset)
    inside_green=fraction([x,y,x+w,y+h])
    if inside_red<.75 or red[0]['confidence']<.65:
        if result.classification!='normal' or min(inside_red,inside_green)<.50:return result
        if not red_support(image,result.needle_line,segment_box_interval(result.needle_line,inset),margin):return result
        result.measurement_details['red_pixel_veto']=True
    result.measurement_details['red_check']=dict(box=a.tolist(),score=red[0]['confidence'],
        red_fraction=inside_red,green_fraction=inside_green,previous_reason=result.reason)
    if result.classification=='normal':
        result.classification='review';result.reason='red_green_conflict'
        result.zone=None;result.readability=0.
    elif inside_green<=.05:
        result.classification='abnormal';result.reason='shaft_inside_red_outside_green'
        result.zone='outside_green';result.readability=1.
    else:return result
    result.reasons=[result.reason];result.reason_text=explain(result.reasons)
    return result

def guard_color_conflict(result,pred):
    """A rectangular green corner may overlap the more strongly supported yellow or red arc."""
    from .geometry import segment_box_interval
    from .reasons import explain
    if result.reason not in ('needle_in_green_box','needle_near_green_box_boundary','needle_too_short_for_box_comparison'):return result
    if not result.needle_line or not result.green_bbox:return result
    x,y,w,h=result.green_bbox
    def fraction(box):
        hit=segment_box_interval(result.needle_line,box)
        return float(hit[1]-hit[0]) if hit else 0.
    green=fraction([x,y,x+w,y+h])
    support=[]
    for color in ('red','yellow'):
        zones=suppress_nested_needles(boxes(pred,color,.65),.90)
        for row in zones:
            rect=np.array(row['xyxy'])
            size=rect[2:]-rect[:2]
            if min(size)<12 or not .25<=np.prod(size)/(w*h)<=4:continue
            margin=max(4.,min(size)*.06)
            inner=fraction(rect+[margin,margin,-margin,-margin])
            # Compare like-for-like rectangles for a veto. Only the inset zone
            # can support an abnormal classification.
            whole=fraction(rect)
            if whole>=.5 and whole>=green+.20:support.append((color,inner,row,len(zones)))
    if not support:return result
    color,inside,row,count=max(support,key=lambda v:v[1])
    result.measurement_details['color_check']=dict(color=color,score=row['confidence'],inner_fraction=inside,zone_fraction=fraction(row['xyxy']),
        green_fraction=green,box=row['xyxy'],previous_reason=result.reason)
    if result.classification=='normal':
        result.classification='review';result.readability=0.;result.zone=None
        result.reason='dominant_color_conflict'
    elif (len(support)==count==1 and min(result.needle_confidence,result.yolo_confidence)>=.55
          and inside>=.75 and green<=.05):
        result.classification='abnormal';result.readability=1.;result.zone='outside_green'
        result.reason='shaft_inside_'+color+'_outside_green'
    else:return result
    result.reasons=[result.reason];result.reason_text=explain(result.reasons)
    return result

def enhance_patch(patch):
    """Bound the local brightness correction and avoid saturating highlights."""
    hsv=cv2.cvtColor(patch,cv2.COLOR_BGR2HSV)
    v=hsv[:,:,2]
    gamma=.78 if np.median(v)<110 else 1.13 if np.median(v)>175 else 1.
    v=cv2.LUT(v,np.rint(255*(np.arange(256)/255)**gamma).astype('uint8'))
    hsv[:,:,2]=cv2.addWeighted(v,.60,cv2.createCLAHE(1.7,(4,4)).apply(v),.40,0)
    hsv[:,:,1]=cv2.convertScaleAbs(hsv[:,:,1],alpha=1.18)
    return cv2.cvtColor(hsv,cv2.COLOR_HSV2BGR)

def refit(image,box,settings,debug=False):
    from .pointer import fit_pointer
    h,w=image.shape[:2]
    x,y,X,Y=np.clip(np.rint(box).astype(int),0,[w,h,w,h]).tolist()
    if min(X-x,Y-y)<10:return None
    patch=enhance_patch(image[y:Y,x:X])
    fit=fit_pointer(patch,[0,0,X-x,Y-y],settings,debug)
    if not fit['success']:return None
    m=fit['metrics']
    if m['span_pixels']<.40*np.hypot(X-x,Y-y) or m.get('linearity',10)<5:return None
    fit.update(bbox=[x,y,X-x,Y-y],line=(np.asarray(fit['line'])+[x,y]).tolist())
    m['enhancement']='local_hsv_clahe'
    return fit

def boundary_check(reader,r,image,pred):
    """Use actual measured segments only. Reject any nearby competing color."""
    from .geometry import decide_box,segment_box_interval
    from .reasons import explain
    if r.classification!='review' or r.reason!='needle_near_green_box_boundary':return r
    if min(r.yolo_confidence,r.needle_confidence)<.7 or not r.needle_line or not r.needle_bbox:return r
    x,y,w,h=r.needle_bbox
    r.measurement_details['hsv_used']=True
    if getattr(reader,'dual_fit',False):
        from .dual import fit_dual
        patch=enhance_patch(image[y:y+h,x:x+w])
        fit=fit_dual(patch,[0,0,w,h],reader.config['needle']['fit'])
        if not fit['success']:return r
        fit['line']=(np.asarray(fit['line'])+[x,y]).tolist()
    else:
        fit=refit(image,[x,y,x+w,y+h],reader.config['needle']['fit'])
    if not fit or abs((fit['angle']-r.needle_angle+90)%180-90)>4:return r
    x,y,w,h=r.green_bbox
    cfg=dict(reader.config['decision'],extension_fraction=0.,boundary_fraction=.04,
             minimum_boundary_pixels=3.,minimum_intersection_pixels=max(8.,.1*min(w,h)))
    for line in [r.needle_line,fit['line']]:
        state,_,info=decide_box(line,[x,y,x+w,y+h],**cfg)
        if state!='normal':return r
        for k in ('red','yellow'):
            if any(segment_box_interval(line,b['xyxy']) is not None for b in boxes(pred,k,.35)):return r
    r.measurement_details.update(boundary_recheck=info,enhanced_axis=fit['line'])
    r.reason='green_boundary_confirmed';r.reasons=[r.reason];r.reason_text=explain(r.reasons)
    r.classification='normal';r.zone='green';r.readability=1.
    return r

class SelectedReader(Paired):
    """Load selected route-1 weights on demand. Never substitute another model on a load error."""
    def __init__(self, *, device=None, debug=False, selection=None):
        self._configure(None,debug,device,'route1')
        path=Path(selection) if selection else Path(__file__).parent/'configs/selection.json'
        self.plan=json.loads(path.read_text('utf-8-sig'))
        self.version=self.model_version=self.plan['version']
        self.models={}
        self.paths={}
        self.weights_sha256={}
        if self.config_sha256!=self.plan['workflow_sha256']:
            raise ValueError('Workflow configuration differs from the evaluated version')
        for tag,spec in self.plan['models'].items():
            weight=(path.parent/spec['path']).resolve()
            digest=hashlib.sha256(weight.read_bytes()).hexdigest()
            if digest!=spec['sha256']:raise ValueError('Weight hash mismatch: '+tag)
            self.paths[tag]=weight
            self.weights_sha256[weight.name]=digest
        self.steps=self.plan['steps']
        if not self.steps:raise ValueError('Empty selection')
        for step in self.steps:
            for key in ['green','needle']:
                if step[key] not in self.paths or not 0<step[key+'_min']<=1:raise ValueError('Invalid step '+step['name'])
            if step['size'] not in (640,768,960,1152,1280,1536):raise ValueError('Invalid inference size')
        self._set_step(self.steps[0])

    def _fit_full(self,image,row,cfg):
        if getattr(self,'dual_fit',False):
            from .dual import fit_dual
            fitted=fit_dual(image,row['xyxy'],cfg['fit'],self.debug_enabled)
            self.hsv_attempted |= 'enhanced_deg' in fitted['metrics']
            return fitted
        original=super()._fit_full(image,row,cfg)
        if (self.local_retry and not original['success'] and row['confidence']>=.65
                and original['reason'] in ('needle_edges_missing','needle_line_weak')):
            self.hsv_attempted=True
            improved=refit(image,row['xyxy'],cfg['fit'],self.debug_enabled)
            if improved:
                improved['metrics']['previous_reason']=original['reason']
                return improved
        return original

    def _set_step(self,step):
        self.dual_fit=step.get('dual_fit',False)
        self.local_retry=step.get('local_retry',False)
        self.photo_retry=step.get('photo_retry',False)
        self.weights=self.paths[step['green']]
        self.needle_weights=self.paths[step['needle']]

    def _model(self,tag):
        if tag not in self.models:
            from ultralytics import YOLO
            m=YOLO(str(self.paths[tag]))
            required={key for step in self.steps for key in ['green','needle'] if step[key]==tag}
            if m.task!='detect' or not required.issubset(m.names.values()):
                raise ValueError('Unexpected model classes: '+tag)
            self.models[tag]=m
        return self.models[tag]

    def warmup(self):
        for tag in self.paths:self._model(tag)

    def read(self,image):
        self._set_step(self.steps[0])
        if not isinstance(image,np.ndarray) or image.dtype!=np.uint8 or image.ndim!=3 or image.shape[2]!=3 or min(image.shape[:2])<64:
            return GaugeReader.read(self,image)
        cache={}
        enhanced=None
        def get(tag,size):
            nonlocal enhanced
            if self.photo_retry and enhanced is None:enhanced=enhance_patch(image)
            key=(tag,size,self.photo_retry)
            if key not in cache:
                model=self._model(tag)
                pred=model.predict(enhanced if self.photo_retry else image,imgsz=size,conf=.001,rect=False,device=self.yolo_device,verbose=False)[0]
                cache[key]={'names':list(model.names.values()),'boxes':pred.boxes.data.cpu().tolist()}
            return cache[key]
        return self.run_steps(image,get)

    def run_steps(self,image,get):
        attempts=[]
        self.hsv_attempted=False
        for step in self.steps:
            self._set_step(step)
            if step.get('photo_retry'):self.hsv_attempted=True
            g=get(step['green'],step['size'])
            n=get(step['needle'],step['size'])
            r=self.pair(image,g,n,step['green_min'],step['needle_min'],step['ridge'],step['dedup'])
            if step.get('red_guard',False):r=guard_red(self,r,g,image)
            if step.get('local_retry'):
                r=guard_color_conflict(r,g)
                r=boundary_check(self,r,image,g)
            self.hsv_attempted |= bool(r.measurement_details.get('hsv_used'))
            attempts.append([step['name'],r.reason])
            if r.classification!='review' or r.reason not in RETRY:break
        r.measurement_details.update(selected_step=step['name'],attempts=attempts,hsv_used=self.hsv_attempted,
            green_model=self.weights.name,required_green_confidence=step['green_min'],
            detection_imgsz=step['size'],photo_retry=step.get('photo_retry',False),required_needle_confidence=step['needle_min'])
        if self.debug_enabled:self.debug['result']=r.to_dict()
        return r

def make_reader(config_path=None,debug=False,*,device=None,mode=None):
    if config_path is None and mode in (None,'route1') and (Path(__file__).parent/'configs/selection.json').exists():
        return SelectedReader(debug=debug,device=device)
    return GaugeReader(config_path,debug,device=device,mode=mode)
