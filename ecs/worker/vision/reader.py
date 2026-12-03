"""Deploy-compatible gauge -> calibrated colors -> YOLO needle -> edge fit."""
from __future__ import annotations

import hashlib
import math
from pathlib import Path

import numpy as np
import yaml

from .color import Arc, analyze_color_rules, load_thresholds, validate_geometry
from .background import detect_background, prioritize_rules, validate_background
from .schemas import GaugeResult


def classify_green(angle, arc, green_valid, needle_valid, boundary_margin):
    """Compare a reliable needle with the selected valid green interval."""
    if not green_valid or arc is None:
        return 'review', 'green_zone_unreliable', None
    if not needle_valid or angle is None or not math.isfinite(angle):
        return 'review', 'needle_unreliable', None
    boundary = min(abs((angle - a + 180) % 360 - 180) for a in (arc.start, arc.end))
    if boundary <= boundary_margin:
        return 'review', 'needle_near_green_boundary', None
    if arc.contains(angle):
        return 'normal', 'needle_in_green_zone', 'green'
    return 'abnormal', 'needle_outside_green_zone', 'outside_green'


class GaugeReader:
    """No circle detection. All paths resolve inside the copied vision package."""

    def __init__(self, config_path=None, debug=False, *, weights=None,
                 yolo_conf=None, device=None):
        root = Path(__file__).resolve().parent
        path = Path(config_path).resolve() if config_path else root / 'configs/gauge_models.yaml'
        self.config = yaml.safe_load(path.read_text(encoding='utf-8'))
        validate_geometry(self.config['dial_prior'], self.config['green_arc'])
        if 'dial_background' in self.config:
            validate_background(self.config['dial_background'])
        self.version = self.model_version = str(self.config['model_version'])
        self.debug_enabled, self.debug = debug, {}
        cfg = self.config['yolo']
        self.yolo_conf = float(yolo_conf if yolo_conf is not None else cfg['confidence'])
        if not 0 < self.yolo_conf <= 1:
            raise ValueError('YOLO confidence must be in (0, 1]')
        self.weights = (Path(weights).resolve() if weights else (path.parent / cfg['weights']).resolve())
        self.color_rules = []
        names = set()
        for entry in self.config['color_rules']:
            if not entry['name'] or entry['name'] in names:
                raise ValueError('color rule names must be nonempty and unique')
            names.add(entry['name'])
            rule_path = (path.parent / entry['file']).resolve()
            self.color_rules.append({'name': entry['name'], 'path': rule_path,
                'family': entry.get('family', 'unspecified'),
                'settings': load_thresholds(rule_path),
                'sha256': hashlib.sha256(rule_path.read_bytes()).hexdigest()})
        if not self.color_rules:
            raise ValueError('configure at least one color rule')
        self.thresholds_path = self.color_rules[0]['path']
        self.thresholds = self.color_rules[0]['settings']
        self.thresholds_sha256 = self.color_rules[0]['sha256']
        self.yolo_device = device
        self.annotation = {}
        self._yolo_model = None
        self._needle_detectors = {}
        self.needle_input_scope = self.config['needle'].get('input_scope', 'gauge_roi')
        if self.needle_input_scope not in {'gauge_roi', 'full_image'}:
            raise ValueError('needle input_scope must be gauge_roi or full_image')
        self.needle_models = [{'name': item['name'], 'weights': (path.parent / item['weights']).resolve()}
                              for item in self.config['needle']['models']]
        if not self.needle_models or len({m['name'] for m in self.needle_models}) != len(self.needle_models):
            raise ValueError('needle model list must be nonempty with unique names')
        self.needle_weights = self.needle_models[0]['weights']

    def _load_yolo(self):
        if self._yolo_model is None:
            if not self.weights.is_file():
                raise FileNotFoundError(f'YOLO weights not found: {self.weights}')
            from ultralytics import YOLO
            self._yolo_model = YOLO(str(self.weights))
        return self._yolo_model

    def _detect_roi(self, image):
        cfg = self.config['yolo']
        class_id = int(cfg['class_id'])
        prediction = self._load_yolo().predict(
            source=image, conf=self.yolo_conf, classes=[class_id],
            imgsz=int(cfg['imgsz']), rect=False, device=self.yolo_device, verbose=False)[0]
        height, width = image.shape[:2]
        detections = []
        for box in prediction.boxes:
            confidence = float(box.conf[0].item())
            cls = float(box.cls[0].item())
            raw = [float(value) for value in box.xyxy[0].tolist()]
            if not all(math.isfinite(v) for v in [confidence, cls, *raw]):
                continue
            if int(cls) != class_id or confidence < self.yolo_conf:
                continue
            x1, y1 = max(0, min(width, math.floor(raw[0]))), max(0, min(height, math.floor(raw[1])))
            x2, y2 = max(0, min(width, math.ceil(raw[2]))), max(0, min(height, math.ceil(raw[3])))
            if x2 > x1 and y2 > y1:
                detections.append((confidence, [x1, y1, x2, y2]))
        detections.sort(key=lambda item: item[0], reverse=True)
        if self.debug_enabled:
            self.debug['yolo'] = {'threshold': self.yolo_conf,
                'detections': [{'confidence': score, 'xyxy': box} for score, box in detections],
                'selected': {'confidence': detections[0][0], 'xyxy': detections[0][1]} if detections else None}
        if not detections:
            return None
        confidence, (x1, y1, x2, y2) = detections[0]
        return image[y1:y2, x1:x2].copy(), [x1, y1, x2, y2], confidence

    def _read_needle(self, roi, *, original_image=None, roi_origin=None):
        from .needle import NeedleDetector
        prior = self.config['dial_prior']
        center = (roi.shape[1] * prior['center_x'], roi.shape[0] * prior['center_y'])
        attempts = []
        for entry in self.needle_models:
            name = entry['name']
            if name not in self._needle_detectors:
                self._needle_detectors[name] = NeedleDetector(entry['weights'],
                    config=self.config['needle']['fit'], device=self.yolo_device)
            source_options = ({'original_image': original_image, 'roi_origin': roi_origin}
                              if original_image is not None else {})
            result = self._needle_detectors[name].read(roi, center=center,
                debug=self.debug_enabled, **source_options)
            attempts.append({'model': name, 'success': result['success'],
                'reason': result['reason'], 'confidence': result.get('confidence', 0.),
                'metrics': result.get('metrics', {})})
            result['model'] = name
            result['attempts'] = list(attempts)
            if result['success']:
                break
        return result

    def _finish(self, **values):
        result = GaugeResult(classification=values.pop('classification', 'review'),
            confidence=values.pop('confidence', 0.), readability=values.pop('readability', 0.),
            needle_angle=values.pop('needle_angle', None), green_interval=values.pop('green_interval', None),
            model_version=self.version, thresholds_sha256=self.thresholds_sha256, **values)
        if self.debug_enabled:
            self.debug['result'] = result.to_dict()
        return result

    def read(self, image: np.ndarray) -> GaugeResult:
        self.debug = {'model_version': self.version} if self.debug_enabled else {}
        self.annotation = {}
        if (not isinstance(image, np.ndarray) or image.ndim != 3 or image.shape[2] != 3
                or image.dtype != np.uint8 or min(image.shape[:2]) < 64):
            return self._finish(reason='image_decode_or_size_error')
        detected = self._detect_roi(image)
        if detected is None:
            return self._finish(reason='yolo_gauge_not_found')
        roi, xyxy, yolo_confidence = detected
        x, y, x2, y2 = xyxy
        bbox = [x, y, x2-x, y2-y]
        if min(roi.shape[:2]) < 64:
            return self._finish(reason='yolo_roi_too_small', gauge_bbox=bbox, yolo_confidence=yolo_confidence)
        # HSV is applied at original ROI resolution so user's thresholds keep
        # exactly the tuner's meaning, including upper limits and preprocessing.
        background, background_masks = detect_background(roi, self.config['dial_prior'],
            self.config.get('dial_background'), debug=self.debug_enabled)
        ordered_rules = prioritize_rules(self.color_rules, background)
        background['rule_order'] = [rule['name'] for rule in ordered_rules]
        analysis, rule_results, selected_rule, any_valid = analyze_color_rules(
            roi, ordered_rules, self.config['dial_prior'], self.config['green_arc'], debug=self.debug_enabled)
        source_options = ({'original_image': image, 'roi_origin': (x, y)}
                          if self.needle_input_scope == 'full_image' else {})
        needle = dict(self._read_needle(roi, **source_options))
        if needle.get('success'):
            raw_angle = needle.get('angle')
            if raw_angle is None or not math.isfinite(float(raw_angle)):
                needle.update(success=False, reason='needle_invalid_angle', angle=None)
        green = analysis['arcs'].get('green')
        angle = needle.get('angle') if needle.get('success') else None
        classification, decision, zone = classify_green(angle, green, analysis['green_valid'],
            needle.get('success', False), self.config['decision']['boundary_review_degrees'])
        reasons = []
        if not any_valid:
            reasons.append('green_zone_not_found_all_rules')
        if not needle.get('success'):
            reasons.append(needle['reason'])
        if not reasons:
            reasons.append(decision)
        detail_reasons = list(reasons)
        if not any_valid:
            detail_reasons += [item['reason'] for item in rule_results]
        if not needle.get('success'):
            detail_reasons += [item['reason'] for item in needle.get('attempts', [])]
        detail_reasons = list(dict.fromkeys(detail_reasons))
        # Raw detector scores have a limited, explicit meaning. Geometric
        # evidence and boundary checks determine auto-readability, without
        # mixing unrelated fractions into a synthetic probability.
        green_quality = analysis['color_quality']['green'] if analysis['green_valid'] else 0.
        needle_quality = float(needle.get('metrics', {}).get('inlier_ratio', 0.)) if needle.get('success') else 0.
        readability = float(classification != 'review')
        confidence = min(yolo_confidence, float(needle.get('confidence', 0.))) if needle.get('success') else 0.
        boundary_distance = (min(abs((angle - endpoint + 180) % 360 - 180)
                                 for endpoint in (green.start, green.end))
                             if any_valid and green and angle is not None else None)
        measurement_details = {
            'confidence_definition': 'minimum_gauge_and_valid_needle_yolo_scores_not_classification_probability',
            'readability_definition': 'binary_auto_readable_v1',
            'green_valid': bool(analysis['green_valid']),
            'needle_valid': bool(needle.get('success')),
            'green_angular_coverage': green_quality,
            'green_diagnostic': analysis['diagnostic']['green'],
            'hsv_green': selected_rule['settings']['colors']['green'] if any_valid else None,
            'needle_edge_band_support_ratio': needle_quality,
            'needle_fit_metrics': needle.get('metrics', {}),
            'needle_support_definition': 'fraction_of_usable_canny_points_inside_adaptive_edge_band_not_angle_accuracy',
            'green_coverage_definition': 'mean_smoothed_per_degree_green_pixel_fraction_in_selected_arc',
            'needle_attempts': needle.get('attempts', []),
            'boundary_distance_degrees': boundary_distance,
            'boundary_review_degrees': self.config['decision']['boundary_review_degrees'],
            'dial_prior': self.config['dial_prior'],
            'gauge_yolo_confidence': yolo_confidence,
            'needle_yolo_confidence': float(needle.get('confidence', 0.)),
            'needle_input_scope': self.needle_input_scope,
            'color_rule_calibration': selected_rule['settings'].get('calibration', 'user_tuned'),
        }
        if needle.get('bbox'):
            _, _, nw, nh = needle['bbox']
            cfg = self.config['needle']['fit']
            measurement_details['needle_edge_band_half_width_pixels'] = max(1.5,
                math.hypot(nw, nh) * cfg.get('inlier_distance_fraction', 0.015),
                min(nw, nh) * 0.22)
        needle_bbox = needle.get('bbox')
        if needle_bbox:
            needle_bbox = [round(needle_bbox[0]+x), round(needle_bbox[1]+y),
                           round(needle_bbox[2]), round(needle_bbox[3])]
        line = [[float(p[0]+x), float(p[1]+y)] for p in (needle.get('line') or [])] or None
        tip = needle.get('tip')
        tip = [float(tip[0]+x), float(tip[1]+y)] if tip else None
        result = self._finish(classification=classification, reason=','.join(reasons),
            reasons=detail_reasons, measurement_details=measurement_details, dial_background=background,
            confidence=confidence, readability=readability, zone=zone,
            needle_angle=angle, green_interval=green.as_list() if green and any_valid else None,
            gauge_bbox=bbox, yolo_confidence=yolo_confidence,
            color_intervals={'green': green.as_list()} if green and any_valid else {},
            color_quality=analysis['color_quality'], preprocess_variant='user_thresholds',
            needle_bbox=needle_bbox, needle_line=line, needle_tip=tip,
            needle_confidence=float(needle.get('confidence', 0.)),
            needle_quality=needle_quality, needle_model=needle.get('model'),
            color_rule=selected_rule['name'] if any_valid else None,
            color_rule_results=rule_results)
        result.thresholds_sha256 = selected_rule['sha256']
        # Keep only the selected valid green mask for the production in-memory
        # renderer. It contains ROI pixels and never leaks into JSON results.
        self.annotation = {'green_mask': analysis['zone_masks']['green'] if any_valid else None}
        if self.debug_enabled:
            self.debug.update({'original_shape': list(image.shape[:2]),
                'roi_shape': list(roi.shape[:2]), 'roi_xyxy': xyxy, 'roi_origin': [x, y],
                'working': analysis['image'], 'working_shape': list(roi.shape[:2]), 'scale': 1.,
                'selected_variant': 'user_thresholds', 'arcs': analysis['arcs'],
                'profiles': analysis['profiles'], 'color_masks': analysis['masks'],
                'zone_masks': analysis['zone_masks'], 'sampling_mask': analysis['sampling_mask'],
                'combined_mask': analysis['combined_mask'], 'color_quality': analysis['color_quality'],
                'color_diagnostic': analysis['diagnostic'], 'green_valid': analysis['green_valid'],
                'thresholds': selected_rule['settings'], 'thresholds_sha256': selected_rule['sha256'],
                'color_rule_results': rule_results,
                'color_rule_debug': analysis.get('rule_debug', {}),
                'background_masks': background_masks, 'dial_background': background,
                'needle': needle, 'result': result.to_dict()})
        return result
