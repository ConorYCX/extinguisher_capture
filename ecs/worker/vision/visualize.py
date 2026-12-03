"""In-memory production annotations, independent of local test scripts.

Coordinates in results refer to the original image. ROI masks must have the
unclipped gauge-box height and width. ``annotate_result`` adds a separate black
metadata bar above the image. ``encode_annotation`` produces bounded JPEG
base64 suitable for transport to the web worker.
"""
from __future__ import annotations

import base64
import math
import textwrap
from collections.abc import Mapping

import cv2
import numpy as np

MAX_ANNOTATION_SIDE = 1600
MAX_BASE64_BYTES = 2_000_000
JPEG_QUALITY = 82

GREEN = (45, 220, 45)
GAUGE = (255, 210, 30)
NEEDLE = (30, 230, 255)
CANDIDATE = (0, 145, 255)


def _number(value, default=None):
    try:
        number = float(value)
        return number if math.isfinite(number) else default
    except (TypeError, ValueError):
        return default


def _ascii(value, maximum=400):
    return ' '.join(str(value).encode('ascii', 'replace').decode('ascii').split())[:maximum]


def _data(result):
    if hasattr(result, 'to_dict'):
        result = result.to_dict()
    if not isinstance(result, Mapping):
        raise TypeError('annotation result must be a mapping or provide to_dict()')
    return dict(result)


def _box(value):
    if not isinstance(value, (list, tuple, np.ndarray)) or len(value) != 4:
        return None
    values = [_number(item) for item in value]
    if any(item is None for item in values):
        return None
    x, y, w, h = [int(round(item)) for item in values]
    return (x, y, w, h) if w > 0 and h > 0 else None


def _interval(value):
    if not isinstance(value, (list, tuple, np.ndarray)) or len(value) != 2:
        return None
    start, end = (_number(item) for item in value)
    return (start % 360, end % 360) if start is not None and end is not None else None


def _mask_region(mask, bbox, shape):
    """Return clipped image slices and matching mask, preserving ROI offsets."""
    x, y, w, h = bbox
    array = np.asarray(mask)
    if array.ndim != 2 or array.shape != (h, w):
        raise ValueError(f'ROI annotation mask must have shape {(h, w)}, got {array.shape}')
    ih, iw = shape
    left, top, right, bottom = max(0, x), max(0, y), min(iw, x+w), min(ih, y+h)
    if right <= left or bottom <= top:
        return None
    return (slice(top, bottom), slice(left, right),
            array[top-y:bottom-y, left-x:right-x].astype(bool))


def _paint_mask(canvas, mask, bbox, color, fill=False):
    region = _mask_region(mask, bbox, canvas.shape[:2])
    if region is None:
        return
    ys, xs, selected = region
    patch = canvas[ys, xs]
    if fill:
        patch[selected] = (patch[selected] * .6 + np.asarray(color) * .4).astype(np.uint8)
    contours, _ = cv2.findContours(selected.astype(np.uint8), cv2.RETR_EXTERNAL,
                                   cv2.CHAIN_APPROX_SIMPLE)
    cv2.drawContours(patch, contours, -1, color, max(1, round(min(canvas.shape[:2]) / 650)))


def _draw_box(canvas, bbox, color, label):
    if bbox is None:
        return
    x, y, w, h = bbox
    ih, iw = canvas.shape[:2]
    x1, y1 = max(0, min(iw-1, x)), max(0, min(ih-1, y))
    x2, y2 = max(0, min(iw-1, x+w-1)), max(0, min(ih-1, y+h-1))
    if x2 <= x1 or y2 <= y1:
        return
    cv2.rectangle(canvas, (x1, y1), (x2, y2), color, max(2, round(min(ih, iw) / 550)))
    cv2.putText(canvas, label, (x1+3, max(17, y1-6)), cv2.FONT_HERSHEY_SIMPLEX,
                max(.42, min(1., iw / 1600 * .7)), color, 1, cv2.LINE_AA)


def _line_points(line):
    try:
        array = np.asarray(line, dtype=float)
        if array.shape != (2, 2) or not np.isfinite(array).all():
            return None
        # Do not let bad detector coordinates overflow the OpenCV integer API.
        return np.clip(np.rint(array), -1_000_000, 1_000_000).astype(int)
    except (TypeError, ValueError):
        return None


def _green_hsv(details):
    hsv = details.get('hsv_green') or details.get('green_hsv')
    if not isinstance(hsv, Mapping):
        thresholds = details.get('thresholds')
        hsv = thresholds.get('colors', {}).get('green') if isinstance(thresholds, Mapping) else None
    if not isinstance(hsv, Mapping):
        return 'HSV limits: see saved rule'
    chunks = [f'{channel.upper()}[{hsv.get(channel+"_min", "?")},{hsv.get(channel+"_max", "?")}]'
              for channel in ('h', 's', 'v')]
    if hsv.get('h2_enabled'):
        chunks.append(f'H2[{hsv.get("h2_min", "?")},{hsv.get("h2_max", "?")}]')
    return ' '.join(chunks)


def _metadata(result, details, valid_green):
    reasons = result.get('reasons') or result.get('reason', 'unspecified')
    if isinstance(reasons, (list, tuple)):
        reasons = ', '.join(str(item.get('code') or item.get('reason') or item)
                            if isinstance(item, Mapping) else str(item) for item in reasons)
    angle = _number(result.get('needle_angle'))
    angle_text = f'{angle:.1f} deg' if angle is not None else 'unavailable'
    background = result.get('dial_background') or details.get('dial_background') or {}
    background = background.get('label', 'unavailable') if isinstance(background, Mapping) else str(background)
    conf = _number(result.get('confidence'), 0.)
    gauge_conf = _number(result.get('yolo_confidence'), 0.)
    needle_conf = _number(result.get('needle_confidence'), 0.)
    return [
        f'{result.get("classification", "review").upper()} | reason: {reasons}',
        f'Green: {"valid" if valid_green else "INVALID / unavailable"} | HSV rule: {result.get("color_rule") or details.get("color_rule") or "none"} | {_green_hsv(details)}',
        f'Needle model: {result.get("needle_model") or "none"} | angle: {angle_text} | needle conf: {needle_conf:.3f}',
        f'Dial background: {background} | gauge conf: {gauge_conf:.3f} | detection min score: {conf:.3f}',
        f'Model version: {result.get("model_version", "unavailable")} | right=0 deg, down=90 deg, clockwise',
    ]


def annotate_result(image, result, *, green_mask=None, background_masks=None):
    """Return a BGR annotation with an added metadata bar; never write files.

    Green filling requires both a supplied selected mask and a valid reported
    green interval. Explicit ``green_valid=False`` suppresses filling and arcs.
    Invalid needle candidates may be shown as orange lines labeled INVALID.
    """
    if (not isinstance(image, np.ndarray) or image.dtype != np.uint8 or image.ndim != 3
            or image.shape[2] != 3 or min(image.shape[:2]) < 1):
        raise ValueError('annotation image must be a nonempty uint8 BGR image')
    result = _data(result)
    details = result.get('measurement_details')
    details = details if isinstance(details, Mapping) else {}
    canvas = image.copy()
    gauge_bbox = _box(result.get('gauge_bbox'))
    green_interval = _interval(result.get('green_interval'))
    valid_green = (green_interval is not None and gauge_bbox is not None
                   and bool(result.get('green_valid', details.get('green_valid', True))))
    if gauge_bbox and background_masks:
        palette = {'blue': (240, 130, 30), 'yellow': (50, 210, 230), 'white': (210, 210, 210)}
        if isinstance(background_masks, Mapping):
            for label, mask in background_masks.items():
                _paint_mask(canvas, mask, gauge_bbox, palette.get(str(label), (190, 190, 190)))
    if valid_green and green_mask is not None:
        _paint_mask(canvas, green_mask, gauge_bbox, GREEN, fill=True)
    _draw_box(canvas, gauge_bbox, GAUGE, 'YOLO gauge')
    if valid_green:
        x, y, w, h = gauge_bbox
        prior = details.get('dial_prior') or {}
        prior = prior if isinstance(prior, Mapping) else {}
        cx = x + w * _number(prior.get('center_x'), .5)
        cy = y + h * _number(prior.get('center_y'), .5)
        base = min(w, h) * _number(prior.get('base_radius_fraction'), .46)
        inner, outer = _number(prior.get('ring_inner_fraction'), .4), _number(prior.get('ring_outer_fraction'), .94)
        radius = max(1, round(base * (inner + outer) / 2))
        start, end = green_interval
        length = (end - start) % 360
        cv2.ellipse(canvas, (round(cx), round(cy)), (radius, radius), 0,
                    start, start + length, GREEN, max(2, round(min(w, h) / 180)), cv2.LINE_AA)
    line = _line_points(result.get('needle_line'))
    needle_valid = (_number(result.get('needle_angle')) is not None
                    and bool(details.get('needle_valid', True)))
    _draw_box(canvas, _box(result.get('needle_bbox')), NEEDLE if needle_valid else CANDIDATE,
              'YOLO needle' if needle_valid else 'Needle candidate INVALID')
    if line is not None:
        color = NEEDLE if needle_valid else CANDIDATE
        thickness = max(2, round(min(image.shape[:2]) / 450))
        p1, p2 = map(tuple, line)
        if needle_valid:
            cv2.arrowedLine(canvas, p1, p2, color, thickness, cv2.LINE_AA, tipLength=.15)
        else:
            cv2.line(canvas, p1, p2, color, thickness, cv2.LINE_AA)
    # Metadata has its own black pixels; it never obscures any original image.
    scale = max(.42, min(1., image.shape[1] / 1600 * .68))
    line_height = max(20, round(33 * scale / .68))
    max_chars = max(16, int(max(1, image.shape[1] - 24) / (10 * scale)))
    lines = [part for line in _metadata(result, details, valid_green)
             for part in textwrap.wrap(_ascii(line), width=max_chars, break_long_words=True)]
    header = np.zeros((line_height * len(lines) + 16, image.shape[1], 3), np.uint8)
    for index, line in enumerate(lines):
        cv2.putText(header, line, (10, 8 + (index + 1) * line_height - 5),
                    cv2.FONT_HERSHEY_SIMPLEX, scale, (235, 235, 235), 1, cv2.LINE_AA)
    return np.concatenate((header, canvas), axis=0)


def encode_annotation(image, result, *, green_mask=None, background_masks=None):
    """Return JPEG base64 ASCII, <=2,000,000 bytes, without filesystem writes."""
    canvas = annotate_result(image, result, green_mask=green_mask, background_masks=background_masks)
    ratio = min(1., MAX_ANNOTATION_SIDE / max(canvas.shape[:2]))
    if ratio < 1:
        canvas = cv2.resize(canvas, (max(1, round(canvas.shape[1] * ratio)),
                                    max(1, round(canvas.shape[0] * ratio))), interpolation=cv2.INTER_AREA)
    quality = JPEG_QUALITY
    while True:
        ok, encoded = cv2.imencode('.jpg', canvas, [cv2.IMWRITE_JPEG_QUALITY, quality])
        if not ok:
            raise ValueError('failed to encode annotation JPEG')
        payload = base64.b64encode(encoded).decode('ascii')
        if len(payload) <= MAX_BASE64_BYTES:
            return payload
        if quality > 55:
            quality -= 10
        else:
            canvas = cv2.resize(canvas, (max(1, round(canvas.shape[1] * .8)),
                                        max(1, round(canvas.shape[0] * .8))), interpolation=cv2.INTER_AREA)
            quality = JPEG_QUALITY
