"""Portable result and candidate illustrations for both routes."""
import base64
import cv2
import numpy as np

def annotate_result(image,result,*,needle_mask_polygon=None,**kwargs):
    if hasattr(result,'to_dict'):result=result.to_dict()
    canvas=image.copy();height,width=canvas.shape[:2]
    polygon=needle_mask_polygon or result.get('measurement_details',{}).get('needle_mask_polygon')
    if polygon:
        overlay=canvas.copy();cv2.fillPoly(overlay,[np.rint(polygon).astype(np.int32)],(255,170,0));canvas=cv2.addWeighted(canvas,.7,overlay,.3,0)
    for key,color in [('green_bbox',(0,220,0)),('needle_bbox',(0,220,255))]:
        if result.get(key):
            x,y,w,h=result[key];cv2.rectangle(canvas,(x,y),(x+w-1,y+h-1),color,max(2,width//700))
    line=result.get('needle_line')
    if line:
        a,b=np.rint(line).astype(int);cv2.line(canvas,tuple(a),tuple(b),(0,220,255),max(2,width//600),cv2.LINE_AA)
    hit=result.get('measurement_details',{}).get('decision',{}).get('intersection')
    if hit:cv2.circle(canvas,tuple(np.rint(hit).astype(int)),7,(255,0,255),-1)
    details=result.get('measurement_details',{})
    texts=[f"{result.get('classification','review').upper()} | {result.get('reason')}",
           f"{result.get('model_version')} | needle threshold {details.get('required_needle_confidence',.5):.2f} | needle score {result.get('needle_confidence',0):.3f}",
           f"Axis {result.get('needle_angle')} deg (0..180) | finite shaft vs YOLO green rectangle | no dial-center / HSV"]
    header=np.zeros((105,width,3),np.uint8)
    for i,text in enumerate(texts):cv2.putText(header,text,(8,26+i*30),0,min(.65,width/1800),(240,240,240),1,cv2.LINE_AA)
    return np.vstack([header,canvas])

def annotate_candidates(image,result,candidates):
    canvas=image.copy();colors=[(0,220,255),(255,80,50),(60,220,50),(230,40,230)]
    for i,fit in enumerate(candidates):
        color=colors[i%len(colors)]
        if fit.get('mask_polygon'):cv2.polylines(canvas,[np.rint(fit['mask_polygon']).astype(np.int32)],True,color,2)
        if fit.get('line'):
            pts=np.rint(fit['line']).astype(int);cv2.line(canvas,tuple(pts[0]),tuple(pts[1]),color,2,cv2.LINE_AA)
            cv2.putText(canvas,f"#{i+1} {fit.get('confidence',0):.2f}",tuple(pts.mean(0).astype(int)),0,.5,color,1,cv2.LINE_AA)
    if result.get('green_bbox'):
        x,y,w,h=result['green_bbox'];padding=int(max(w,h)*.2)
        left,top=max(0,x-padding),max(0,y-padding);right,bottom=min(image.shape[1],x+w+padding),min(image.shape[0],y+h+padding)
        canvas=canvas[top:bottom,left:right]
    return canvas

def encode_annotation(image,result,**kwargs):
    rendered=annotate_result(image,result,**kwargs)
    ratio=min(1.,1600/max(rendered.shape[:2]))
    if ratio<1:rendered=cv2.resize(rendered,None,fx=ratio,fy=ratio,interpolation=cv2.INTER_AREA)
    ok,jpeg=cv2.imencode('.jpg',rendered,[cv2.IMWRITE_JPEG_QUALITY,82])
    if not ok:raise ValueError('annotation_render_failed')
    return base64.b64encode(jpeg).decode('ascii')
