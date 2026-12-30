"""Portable ECS reader: color_zone green ROI + full-image or crop needle model."""
from pathlib import Path
import hashlib
import math
import cv2
import numpy as np
import yaml
from .schemas import GaugeResult
from .pointer import fit_pointer,fit_mask_axis,suppress_nested_needles
from .geometry import decide_box

MODES={'route1':'全图指针检测','route2':'绿区指针分割'}

class GaugeReader:
    def __init__(self,config_path=None,debug=False,*,device=None,mode=None):
        path=self._configure(config_path,debug,device,mode)
        self.weights=(path.parent/self.config['detector']['weights']).resolve()
        key='full_weights' if self.mode=='route1' else 'crop_weights'
        self.needle_weights=(path.parent/self.config['needle'][key]).resolve()
        # The local workspace retains the legacy baselines and crop segmenter.
        if path == (Path(__file__).parent/'configs/workflow.yaml').resolve():
            local = Path(__file__).resolve().parents[3] / 'weights'
            if (local.parent/'scripts/train_route1.py').is_file():
                self.weights = local / self.weights.name
                self.needle_weights = local / self.needle_weights.name
        for p in [self.weights,self.needle_weights]:
            if not p.is_file():raise FileNotFoundError(p)
        self.weights_sha256={p.name:hashlib.sha256(p.read_bytes()).hexdigest() for p in [self.weights,self.needle_weights]}

    def _configure(self,config_path,debug,device,mode):
        path=Path(config_path).resolve() if config_path else Path(__file__).parent/'configs/workflow.yaml'
        self.config=yaml.safe_load(path.read_text(encoding='utf-8-sig'))
        self.mode=mode or self.config['detection_mode']
        if self.mode not in MODES:raise ValueError('mode must be route1 or route2')
        self.version=self.model_version='gauge-'+self.mode+'-v3.0.0'
        self.yolo_device=device if device is not None else self.config.get('device','cpu')
        self.debug_enabled=debug;self.debug={};self.annotation={}
        self.config_sha256=hashlib.sha256(path.read_bytes()).hexdigest()
        for confidence in [self.config['detector']['confidence'],self.config['needle']['confidence']]:
            if not 0<float(confidence)<=1:raise ValueError('YOLO confidence must be in (0,1]')
        self._yolo_model=None;self._needle_model=None
        return path

    def _load_yolo(self):
        if self._yolo_model is None:
            from ultralytics import YOLO
            self._yolo_model=YOLO(str(self.weights))
            if self._yolo_model.names.get(2)!='green':raise ValueError('color_zone must contain green class 2')
        return self._yolo_model

    def _load_needle(self):
        if self._needle_model is None:
            from ultralytics import YOLO
            self._needle_model=YOLO(str(self.needle_weights))
            if self._needle_model.names!={0:'needle'}:raise ValueError('Expected a needle-only model')
            if self.mode=='route2' and self._needle_model.task!='segment':raise ValueError('route2 requires a segmentation model')
            if self.mode=='route1' and self._needle_model.task!='detect':raise ValueError('route1 requires a detection model')
        return self._needle_model

    def _boxes(self,result,model,image,mask=False):
        h,w=image.shape[:2];rows=[]
        for index,box in enumerate(result.boxes):
            xy=np.asarray(box.xyxy[0].tolist(),float);score=float(box.conf.item());cls=int(box.cls.item())
            if not np.isfinite(xy).all() or not math.isfinite(score):continue
            xy[[0,2]]=np.clip(xy[[0,2]],0,w);xy[[1,3]]=np.clip(xy[[1,3]],0,h)
            if xy[2]<=xy[0] or xy[3]<=xy[1]:continue
            row={'name':model.names[cls],'class_id':cls,'confidence':score,'xyxy':xy.tolist()}
            if mask:row['mask_polygon']=result.masks.xy[index].tolist() if result.masks is not None else []
            rows.append(row)
        return rows

    def _predict_green(self,image):
        model=self._load_yolo();cfg=self.config['detector']
        pred=model.predict(image,imgsz=cfg['imgsz'],conf=cfg['confidence'],rect=False,device=self.yolo_device,verbose=False)[0]
        # Other color classes and color_zone's old needle output do not participate in decisions.
        return [r for r in self._boxes(pred,model,image) if r['name']=='green']

    def _predict_needle(self,image):
        model=self._load_needle();cfg=self.config['needle']
        pred=model.predict(image,imgsz=cfg['full_imgsz' if self.mode=='route1' else 'crop_imgsz'],
            conf=cfg['confidence'],rect=False,device=self.yolo_device,verbose=False)[0]
        return [r for r in self._boxes(pred,model,image,mask=self.mode=='route2') if r['name']=='needle']

    def _finish(self,reason,classification='review',**values):
        details=values.pop('measurement_details',{})
        details.update(detection_mode=self.mode,decision_method='finite_fitted_needle_segment_vs_yolo_green_rectangle',
            confidence_definition='minimum_green_and_valid_needle_yolo_scores_not_classification_probability',
            required_needle_confidence=self.config['needle']['confidence'],gauge_detection_enabled=False,hsv_used=False,
            angle_definition='undirected_axis_modulo_180_image_right_zero_clockwise',
            green_interval_definition=('finite_segment_with_optional_radial_check' if getattr(self,'dual_fit',False) else 'not_applicable_no_dial_center'),weights_sha256=self.weights_sha256,
            needle_model=self.needle_weights.name,needle_input_scope='full_image' if self.mode=='route1' else 'green_crop')
        result=GaugeResult(classification=classification,confidence=values.pop('confidence',0.),
            readability=float(classification!='review'),needle_angle=values.pop('needle_angle',None),
            green_interval=None,model_version=self.version,reason=reason,measurement_details=details,
            needle_model=self.needle_weights.name,**values)
        if self.debug_enabled:self.debug['result']=result.to_dict()
        return result

    def _fit_full(self,image,row,cfg):
        return fit_pointer(image,row['xyxy'],cfg['fit'],self.debug_enabled)

    def read(self,image):
        self.debug={};self.annotation={}
        if not isinstance(image,np.ndarray) or image.dtype!=np.uint8 or image.ndim!=3 or image.shape[2]!=3 or min(image.shape[:2])<64:
            return self._finish('image_decode_or_size_error')
        details={'green_valid':False,'needle_valid':False}
        greens=sorted([d for d in self._predict_green(image) if d['confidence']>=self.config['detector']['confidence']],key=lambda d:d['confidence'],reverse=True)
        if self.debug_enabled:self.debug['detections']=greens.copy()
        if not greens:return self._finish('yolo_green_not_found',measurement_details=details)
        green=greens[0];h,w=image.shape[:2];box=np.rint(green['xyxy']).astype(int)
        box[[0,2]]=np.clip(box[[0,2]],0,w);box[[1,3]]=np.clip(box[[1,3]],0,h)
        x1,y1,x2,y2=box.tolist();bbox=[x1,y1,x2-x1,y2-y1]
        common={'green_bbox':bbox,'yolo_confidence':green['confidence'],'measurement_details':details}
        if len(greens)>1 and greens[1]['confidence']/green['confidence']>=self.config['detector']['ambiguity_ratio']:
            return self._finish('green_regions_ambiguous',**common)
        if min(bbox[2:])<12:return self._finish('green_roi_too_small',**common)
        details.update(green_valid=True,green_yolo_confidence=green['confidence'])
        crop=image[y1:y2,x1:x2]
        if self.debug_enabled:self.debug['green_crop']=crop.copy()
        predictions=self._predict_needle(image if self.mode=='route1' else crop)
        if self.mode=='route2':
            for row in predictions:
                row['xyxy']=(np.asarray(row['xyxy'])+[x1,y1,x1,y1]).tolist()
                if row.get('mask_polygon'):row['mask_polygon']=(np.asarray(row['mask_polygon'])+[x1,y1]).tolist()
        if self.debug_enabled:self.debug['detections']+=predictions;self.debug['needle_predictions']=predictions
        cfg=self.config['needle']
        predictions=[d for d in predictions if d['confidence']>=cfg['confidence']]
        details['needle_candidates_before_deduplication']=len(predictions)
        needles=suppress_nested_needles(predictions,cfg['duplicate_box_containment'])
        details['needle_candidates_after_deduplication']=len(needles)
        center=(box[:2]+box[2:])/2;diagonal=float(np.linalg.norm(box[2:]-box[:2]));fits=[]
        for row in needles:
            ncenter=(np.asarray(row['xyxy'][:2])+row['xyxy'][2:])/2
            if np.linalg.norm(ncenter-center)>diagonal*cfg['association_green_diagonal']:continue
            if self.mode=='route2':fit=fit_mask_axis(image,row.get('mask_polygon',[]),self.debug_enabled)
            else:fit=self._fit_full(image,row,cfg)
            fit['confidence']=row['confidence'];fits.append(fit)
        if self.debug_enabled:self.debug['fitted_candidates']=[{k:v for k,v in f.items() if k!='debug'} for f in fits]
        fits.sort(key=lambda f:(f['success'],f['confidence']),reverse=True)
        missing='needle_yolo_not_found' if self.mode=='route1' else 'crop_needle_not_found'
        fitted=fits[0] if fits else {'success':False,'reason':missing,'confidence':0.,'metrics':{}}
        comparisons=[];conflict=False
        if fitted['success']:
            for other in fits[1:]:
                if not other['success']:continue
                ratio=other['confidence']/fitted['confidence']
                angle=abs((other['angle']-fitted['angle']+90)%180-90)
                distance=float(np.linalg.norm(np.mean(other['line'],axis=0)-np.mean(fitted['line'],axis=0)))
                triggers=ratio>=cfg['ambiguity_confidence_ratio'] and (angle>cfg['ambiguity_axis_degrees'] or distance>diagonal*cfg['ambiguity_position_fraction'])
                comparisons.append({'confidence_ratio':ratio,'axis_difference_degrees':angle,'center_distance_pixels':distance,'triggers_review':bool(triggers)})
                conflict|=bool(triggers)
        if conflict:fitted=dict(fitted,success=False,reason='needle_candidates_ambiguous')
        if self.debug_enabled:self.debug['needle']=fitted
        details.update(needle_yolo_confidence=fitted['confidence'],needle_valid=bool(fitted['success']),
            needle_fit_metrics=fitted['metrics'],candidate_comparisons=comparisons)
        if not fitted['success']:
            return self._finish(fitted['reason'],needle_confidence=fitted['confidence'],**common)
        state,reason,decision=decide_box(fitted['line'],box,**self.config['decision'])
        if self.mode=='route2' and state=='abnormal':state,reason='review','crop_needle_not_inside'
        details['decision']=decision
        if fitted.get('mask_polygon'):details['needle_mask_polygon']=fitted['mask_polygon']
        self.annotation={'needle_mask_polygon':fitted.get('mask_polygon')}
        return self._finish(reason,classification=state,confidence=min(green['confidence'],fitted['confidence']),
            needle_confidence=fitted['confidence'],needle_angle=fitted['angle'],needle_line=fitted['line'],
            needle_bbox=fitted['bbox'],zone='green' if state=='normal' else ('outside_green' if state=='abnormal' else None),**common)
