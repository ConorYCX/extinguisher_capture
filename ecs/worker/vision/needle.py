"""YOLO needle region detection and Canny-edge robust line fitting.

All coordinates returned by this module are relative to the supplied gauge ROI.
Angles use image coordinates: right=0, down=90, increasing clockwise. A fitted
axis is directed toward the endpoint farther from the supplied dial center;
the center-to-tip angle is NOT substituted for the fitted line direction.
"""
from __future__ import annotations

import math
from pathlib import Path
from typing import Any

import cv2
import numpy as np


DEFAULT_NEEDLE_CONFIG = {
    "confidence": 0.70,
    "class_id": 0,
    "imgsz": 960,
    "canny_low": 40,
    "canny_high": 120,
    "blur_kernel": 3,
    "border_pixels": 2,
    "normalize_contrast": True,
    "center_exclusion_fraction": 0.15,
    "max_radial_deviation_degrees": 40.0,
    # A stricter final check can reject an uncertain fit without changing the
    # proposals or replacing its measured direction with the radial prior.
    "max_fitted_radial_deviation_degrees": 40.0,
    "max_center_distance_fraction": 0.28,
    "ransac_trials": 160,
    "inlier_distance_fraction": 0.015,
    "minimum_edge_points": 12,
    "minimum_span_fraction": 0.38,
    "minimum_inlier_ratio": 0.15,
    "minimum_linearity": 3.0,
    "direction_margin_fraction": 0.08,
    "candidate_ambiguity_ratio": 0.85,
    "candidate_angle_difference_degrees": 12.0,
}


def _settings(config: dict | None) -> dict:
    cfg = DEFAULT_NEEDLE_CONFIG.copy()
    if config:
        unknown = set(config) - set(cfg)
        if unknown:
            raise ValueError(f"unknown needle configuration keys: {sorted(unknown)}")
        cfg.update(config)
    if not 0 < float(cfg["confidence"]) <= 1:
        raise ValueError("needle confidence must be in (0, 1]")
    if type(cfg["blur_kernel"]) is not int or cfg["blur_kernel"] < 1 or cfg["blur_kernel"] % 2 == 0:
        raise ValueError("needle blur_kernel must be a positive odd number")
    if not 0 <= float(cfg["canny_low"]) < float(cfg["canny_high"]):
        raise ValueError("invalid needle Canny thresholds")
    for name in ("class_id", "border_pixels"):
        if type(cfg[name]) is not int or cfg[name] < 0:
            raise ValueError(f"needle {name} must be a nonnegative integer")
    for name in ("imgsz", "ransac_trials", "minimum_edge_points"):
        if type(cfg[name]) is not int or cfg[name] < 2:
            raise ValueError(f"needle {name} must be an integer >= 2")
    for name in ("center_exclusion_fraction", "max_center_distance_fraction",
                 "inlier_distance_fraction", "minimum_span_fraction",
                 "minimum_inlier_ratio", "direction_margin_fraction", "candidate_ambiguity_ratio"):
        if not math.isfinite(float(cfg[name])) or not 0 <= float(cfg[name]) <= 1:
            raise ValueError(f"needle {name} must be in [0, 1]")
    for name in ("max_radial_deviation_degrees", "max_fitted_radial_deviation_degrees",
                 "candidate_angle_difference_degrees"):
        if not math.isfinite(float(cfg[name])) or not 0 < float(cfg[name]) < 90:
            raise ValueError(f"needle {name} must be in (0, 90)")
    if not math.isfinite(float(cfg["minimum_linearity"])) or float(cfg["minimum_linearity"]) < 1:
        raise ValueError("needle minimum_linearity must be finite and >= 1")
    if not isinstance(cfg["normalize_contrast"], bool):
        raise ValueError("needle normalize_contrast must be a boolean")
    return cfg


def _failure(reason: str, bbox=None, **extra) -> dict[str, Any]:
    return {"success": False, "reason": reason, "bbox": bbox,
            "confidence": 0.0, "angle": None, "line": None, "tip": None,
            "quality": 0.0, "metrics": {}, **extra}


def full_image_box_to_roi(xyxy, roi_shape, roi_origin):
    """Accept a full-image detection centered in this gauge and clip to its ROI.

    The center test uses the original predicted box, before clipping. This
    prevents an unrelated object outside the gauge from becoming a candidate
    merely because one edge of its predicted box overlaps the gauge.
    """
    coords = np.asarray(xyxy, dtype=float).reshape(4)
    origin = np.asarray(roi_origin, dtype=float).reshape(2)
    height, width = roi_shape[:2]
    if (not np.isfinite(coords).all() or not np.isfinite(origin).all()
            or coords[2] <= coords[0] or coords[3] <= coords[1]):
        return None
    center = (coords[:2] + coords[2:]) / 2
    if not (origin[0] <= center[0] < origin[0]+width and origin[1] <= center[1] < origin[1]+height):
        return None
    coords -= np.tile(origin, 2)
    coords[[0, 2]] = np.clip(coords[[0, 2]], 0, width)
    coords[[1, 3]] = np.clip(coords[[1, 3]], 0, height)
    return coords.tolist() if coords[2] > coords[0] and coords[3] > coords[1] else None


def _clip_segment(ends, bbox):
    """Clip a floating-point fitted segment without rotating its direction."""
    x, y, width, height = bbox
    delta = ends[1] - ends[0]
    start, stop = 0.0, 1.0
    for axis, low, high in ((0, x, x + width - 1), (1, y, y + height - 1)):
        if abs(delta[axis]) < 1e-12:
            continue
        a, b = sorted(((low - ends[0, axis]) / delta[axis],
                       (high - ends[0, axis]) / delta[axis]))
        start, stop = max(start, a), min(stop, b)
    return np.stack((ends[0] + start * delta, ends[0] + stop * delta))


def _paired_edge_midline(edges, origin, pivot, expected, initial_direction, initial_anchor,
                         min_span, min_cos, max_center, tolerance):
    """Use equally spaced cross-section midpoints of a long edge contour.

    A tapered needle has unequal side slopes and unequal edge-point density.
    Fitting all edge pixels can therefore follow one long side. Taking the
    midpoint of the two transverse edge envelopes gives each axial section one
    vote and follows the needle middle, including wide triangular needles.
    """
    contours, _ = cv2.findContours(edges, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_NONE)
    initial_normal = np.array([-initial_direction[1], initial_direction[0]])
    initial_center_distance = abs((pivot - initial_anchor) @ initial_normal)
    best = None
    for contour in contours:
        pts = contour.reshape(-1, 2).astype(float) + origin
        if len(pts) < 24:
            continue
        fitted = cv2.fitLine(pts.astype(np.float32), cv2.DIST_L2, 0, .01, .01).reshape(4)
        direction, anchor = fitted[:2].astype(float), fitted[2:].astype(float)
        direction /= np.linalg.norm(direction)
        if abs(direction @ expected) < min_cos or abs(direction @ initial_direction) < math.cos(math.radians(20)):
            continue
        normal = np.array([-direction[1], direction[0]])
        if abs((pivot - anchor) @ normal) > max_center:
            continue
        axial, transverse = (pts - anchor) @ direction, (pts - anchor) @ normal
        low, high = np.percentile(axial, [5, 95])
        span = high - low
        if span < min_span:
            continue
        midpoints, widths = [], []
        for location in np.linspace(low, high, 20):
            section = transverse[np.abs(axial - location) <= span / 24]
            if len(section) < 4:
                continue
            left, right = np.percentile(section, [10, 90])
            if right - left < max(2, tolerance * .5):
                continue
            midpoints.append(anchor + location * direction + (left + right) / 2 * normal)
            widths.append(right - left)
        if len(midpoints) < 8:
            continue
        # Slender shafts already have nearly parallel borders. A few attached
        # base/reflection pixels can skew their transverse envelope; retain the
        # original robust fit unless the contour supports a genuinely broad
        # needle body along its length.
        if float(np.median(widths)) < span * .09:
            continue
        midpoints = np.asarray(midpoints, np.float32)
        midline = cv2.fitLine(midpoints, cv2.DIST_L2, 0, .005, .005).reshape(4)
        mid_direction, mid_anchor = midline[:2].astype(float), midline[2:].astype(float)
        if abs(mid_direction @ expected) < min_cos:
            continue
        mid_normal = np.array([-mid_direction[1], mid_direction[0]])
        mid_center_distance = abs((pivot - mid_anchor) @ mid_normal)
        # A component attached to printed text can form a broad envelope. Its
        # middle must not move the previously radial line far away from the
        # dial center. This direct geometric consistency check falls back to
        # the original line; it does not force either line through the center.
        allowed_shift = max(tolerance * 2, max_center * .15)
        if mid_center_distance > min(max_center, initial_center_distance + allowed_shift):
            continue
        # Long connected contours near the proposed axis take priority over
        # isolated text strokes. This is internal fit consensus, not a gate.
        consensus = span * math.sqrt(len(pts))
        if best is None or consensus > best[0]:
            best = (consensus, mid_anchor, mid_direction, midpoints, widths)
    return best


def fit_needle_line(image: np.ndarray, bbox_xywh, center=None,
                    config: dict | None = None, debug: bool = False) -> dict[str, Any]:
    """Fit a needle line from edges ONLY inside a clipped YOLO needle box.

    A radial prior rejects dial-ring tangents, but never forces the line through
    the dial center. Degenerate, empty, short, or direction-ambiguous fits fail.
    """
    cfg = _settings(config)
    if not isinstance(image, np.ndarray) or image.ndim != 3 or image.shape[2] != 3 or image.dtype != np.uint8:
        return _failure("needle_invalid_image")
    height, width = image.shape[:2]
    if min(height, width) < 16:
        return _failure("needle_invalid_image")
    try:
        raw = np.asarray(bbox_xywh, dtype=float).reshape(4)
        if not np.isfinite(raw).all():
            return _failure("needle_invalid_bbox")
        x, y, bw, bh = raw
        if bw <= 0 or bh <= 0:
            return _failure("needle_invalid_bbox")
        x1, y1 = max(0, math.floor(x)), max(0, math.floor(y))
        x2, y2 = min(width, math.ceil(x + bw)), min(height, math.ceil(y + bh))
        bbox = [x1, y1, x2 - x1, y2 - y1]
        if min(bbox[2:]) < 6:
            return _failure("needle_roi_too_small", bbox)
        origin = np.array([x1, y1], dtype=float)
        pivot = np.array(center if center is not None else (width / 2, height / 2), dtype=float).reshape(2)
        if not np.isfinite(pivot).all():
            return _failure("needle_invalid_center", bbox)
    except (TypeError, ValueError, OverflowError):
        return _failure("needle_invalid_bbox")
    crop = image[y1:y2, x1:x2]
    gray = cv2.cvtColor(crop, cv2.COLOR_BGR2GRAY)
    if cfg["normalize_contrast"]:
        lo, hi = np.percentile(gray, [2, 98])
        if hi - lo > 8:
            gray = np.clip((gray.astype(float) - lo) * 255 / (hi - lo), 0, 255).astype(np.uint8)
    gray = cv2.GaussianBlur(gray, (int(cfg["blur_kernel"]),) * 2, 0)
    edges = cv2.Canny(gray, int(cfg["canny_low"]), int(cfg["canny_high"]), L2gradient=True)
    border = int(cfg["border_pixels"])
    if border:
        edges[:border] = edges[-border:] = 0
        edges[:, :border] = edges[:, -border:] = 0
    yy, xx = np.indices(edges.shape)
    dial_radius = min(width, height) / 2
    outside_hub = np.hypot(xx + x1 - pivot[0], yy + y1 - pivot[1]) >= dial_radius * float(cfg["center_exclusion_fraction"])
    edges[~outside_hub] = 0
    points = np.column_stack(np.nonzero(edges)[::-1]).astype(float) + origin
    dbg = {"edges": edges, "crop_origin": origin.tolist(), "crop": crop} if debug else None
    failure = lambda reason, metrics=None: _failure(reason, bbox, metrics=metrics or {}, **({"debug": dbg} if debug else {}))
    if len(points) < int(cfg["minimum_edge_points"]):
        return failure("needle_edges_missing", {"edge_points": len(points)})
    expected = origin + np.array([bbox[2], bbox[3]]) / 2 - pivot
    expected_length = np.linalg.norm(expected)
    if expected_length < dial_radius * .05:
        return failure("needle_direction_ambiguous")
    expected /= expected_length
    diagonal = math.hypot(bbox[2], bbox[3])
    tolerance = max(1.5, diagonal * float(cfg["inlier_distance_fraction"]))
    min_span = diagonal * float(cfg["minimum_span_fraction"])
    min_cos = math.cos(math.radians(float(cfg["max_radial_deviation_degrees"])))
    max_center = dial_radius * float(cfg["max_center_distance_fraction"])
    # Deterministic proposals make model comparisons reproducible.
    rng = np.random.default_rng(704)
    proposals = []
    v = cv2.fitLine(points.astype(np.float32), cv2.DIST_HUBER, 0, .01, .01).reshape(4)
    proposals.append((v[2:].astype(float), v[:2].astype(float)))
    proposals.append((points.mean(axis=0), expected))
    for _ in range(int(cfg["ransac_trials"])):
        a, b = points[rng.choice(len(points), 2, replace=False)]
        direction = b - a
        norm = np.linalg.norm(direction)
        if norm >= max(6, min_span / 3):
            proposals.append((a, direction / norm))
    best = None
    for anchor, direction in proposals:
        if abs(float(direction @ expected)) < min_cos:
            continue
        normal = np.array([-direction[1], direction[0]])
        center_distance = abs(float((pivot - anchor) @ normal))
        if center_distance > max_center:
            continue
        residual = abs((points - anchor) @ normal)
        inliers = residual <= tolerance
        if int(inliers.sum()) < int(cfg["minimum_edge_points"]):
            continue
        projections = (points[inliers] - anchor) @ direction
        span = float(np.percentile(projections, 97) - np.percentile(projections, 3))
        if span < min_span:
            continue
        ratio = float(inliers.mean())
        score = span / diagonal * math.sqrt(ratio) / (1 + center_distance / dial_radius)
        if best is None or score > best[0]:
            best = (score, anchor, direction, inliers)
    if best is None:
        return failure("needle_no_radial_line", {"edge_points": len(points)})
    _, anchor, direction, inliers = best
    # Include the parallel second needle edge when it is close enough. This
    # estimates the needle's middle rather than treating one border as its axis.
    band = max(tolerance, min(bbox[2], bbox[3]) * .22)
    normal = np.array([-direction[1], direction[0]])
    selected = abs((points - anchor) @ normal) <= band
    v = cv2.fitLine(points[selected].astype(np.float32), cv2.DIST_HUBER, 0, .005, .005).reshape(4)
    direction, anchor = v[:2].astype(float), v[2:].astype(float)
    direction /= np.linalg.norm(direction)
    midline = _paired_edge_midline(edges, origin, pivot, expected, direction, anchor,
                                  min_span, min_cos, max_center, tolerance)
    if midline is not None:
        _, anchor, direction, midpoint_support, section_widths = midline
        direction /= np.linalg.norm(direction)
    normal = np.array([-direction[1], direction[0]])
    residuals = abs((points - anchor) @ normal)
    inliers = residuals <= max(tolerance, band)
    support = points[inliers]
    projections = (support - anchor) @ direction
    low, high = np.percentile(projections, [3, 97])
    ends = _clip_segment(np.stack((anchor + low * direction, anchor + high * direction)), bbox)
    distances = np.linalg.norm(ends - pivot, axis=1)
    tip_index = int(np.argmax(distances))
    tip, base = ends[tip_index], ends[1 - tip_index]
    oriented = tip - base
    angle = math.degrees(math.atan2(oriented[1], oriented[0])) % 360
    span = float(np.linalg.norm(ends[1] - ends[0]))
    covariance = np.cov(support.T)
    eigen = np.linalg.eigvalsh(covariance)
    linearity = float(eigen[-1] / max(eigen[0], 1e-6))
    center_distance = abs(float((pivot - anchor) @ normal))
    radial_deviation = math.degrees(math.acos(float(np.clip(abs(direction @ expected), 0, 1))))
    direction_margin = float(abs(distances[1] - distances[0]) / max(span, 1e-6))
    metrics = {
        "edge_points": int(len(points)), "inlier_points": int(inliers.sum()),
        "inlier_ratio": float(inliers.mean()), "span_pixels": span,
        "span_fraction": span / diagonal, "residual_rmse": float(np.sqrt(np.mean(residuals[inliers] ** 2))),
        "linearity": linearity, "center_distance_pixels": center_distance,
        "center_distance_fraction": center_distance / dial_radius,
        "radial_deviation_degrees": radial_deviation, "direction_margin": direction_margin,
        "line_method": "paired_edge_midpoints" if midline is not None else "robust_edge_line",
    }
    reason = None
    if span < min_span or metrics["inlier_ratio"] < float(cfg["minimum_inlier_ratio"]):
        reason = "needle_line_weak"
    elif linearity < float(cfg["minimum_linearity"]):
        reason = "needle_not_linear"
    elif center_distance > max_center or radial_deviation > min(
            float(cfg["max_radial_deviation_degrees"]),
            float(cfg["max_fitted_radial_deviation_degrees"])):
        reason = "needle_line_not_radial"
    elif direction_margin < float(cfg["direction_margin_fraction"]):
        reason = "needle_direction_ambiguous"
    quality = float(np.clip(min(1, span / diagonal) * math.sqrt(metrics["inlier_ratio"])
                            * min(1, linearity / 20) / (1 + center_distance / dial_radius), 0, 1))
    result = {"success": reason is None, "reason": reason or "needle_line_fitted",
              "bbox": bbox, "confidence": 0.0, "angle": float(angle) if reason is None else None,
              "line": [base.tolist(), tip.tolist()], "tip": tip.tolist(), "quality": quality,
              "metrics": metrics}
    if debug:
        inlier_mask = np.zeros(edges.shape, np.uint8)
        local = np.rint(points[inliers] - origin).astype(int)
        inlier_mask[local[:, 1], local[:, 0]] = 255
        result["debug"] = {**dbg, "inlier_mask": inlier_mask, "axis_angle": float(angle),
                           "center": pivot.tolist(), "fitted_anchor": anchor.tolist()}
        if midline is not None:
            result["debug"]["midpoints"] = midpoint_support.tolist()
            result["debug"]["section_widths"] = section_widths
    return result


class NeedleDetector:
    """Cached inference adapter; returned fits always use gauge ROI coordinates."""
    def __init__(self, weights: str | Path, config: dict | None = None,
                 device=None, model=None):
        self.weights = Path(weights).resolve()
        self.config = _settings(config)
        self.device = device
        self.model = model

    def _load_model(self):
        if self.model is None:
            if not self.weights.is_file():
                raise FileNotFoundError(f"Needle weights not found: {self.weights}")
            from ultralytics import YOLO
            self.model = YOLO(str(self.weights))
        return self.model

    def read(self, gauge_roi: np.ndarray, center=None, debug: bool = False, *,
             original_image=None, roi_origin=None) -> dict[str, Any]:
        """Predict on the ROI or original image, then fit only within the ROI."""
        if not isinstance(gauge_roi, np.ndarray) or gauge_roi.ndim != 3 or gauge_roi.shape[2] != 3 or gauge_roi.dtype != np.uint8 or min(gauge_roi.shape[:2]) < 16:
            return _failure("needle_invalid_image")
        source = gauge_roi
        if original_image is not None:
            if (not isinstance(original_image, np.ndarray) or original_image.ndim != 3
                    or original_image.shape[2] != 3 or original_image.dtype != np.uint8
                    or min(original_image.shape[:2]) < 16):
                return _failure("needle_invalid_image")
            try:
                origin = np.asarray(roi_origin, dtype=float).reshape(2)
                if not np.isfinite(origin).all():
                    return _failure("needle_invalid_bbox")
            except (TypeError, ValueError):
                return _failure("needle_invalid_bbox")
            source = original_image
        cfg = self.config
        prediction = self._load_model().predict(
            source=source, conf=float(cfg["confidence"]), classes=[int(cfg["class_id"])],
            imgsz=int(cfg["imgsz"]), rect=False, device=self.device, verbose=False)[0]
        candidates = []
        for box in prediction.boxes:
            confidence = float(box.conf[0].item())
            class_value = float(box.cls[0].item())
            coords = np.asarray(box.xyxy[0].tolist(), float)
            if not math.isfinite(class_value) or class_value != int(cfg["class_id"]) or not math.isfinite(confidence) or confidence < float(cfg["confidence"]) or not np.isfinite(coords).all():
                continue
            x1, y1, x2, y2 = coords
            if x2 <= x1 or y2 <= y1:
                continue
            if original_image is not None:
                local_box = full_image_box_to_roi(coords, gauge_roi.shape, origin)
                if local_box is None:
                    continue
                x1, y1, x2, y2 = local_box
            fitted = fit_needle_line(gauge_roi, [x1, y1, x2 - x1, y2 - y1], center, cfg, debug)
            fitted["confidence"] = confidence
            candidates.append(fitted)
        if not candidates:
            return _failure("needle_yolo_not_found")
        # Geometry is a direct validity check. Among valid fits, use only the
        # model's original confidence; diagnostic quality is never a gate.
        candidates.sort(key=lambda item: (item["success"], item["confidence"]), reverse=True)
        result = candidates[0]
        result["candidate_count"] = len(candidates)
        if result["success"]:
            for alternative in candidates[1:]:
                if not alternative["success"]:
                    continue
                confidence_ratio = alternative["confidence"] / max(result["confidence"], 1e-12)
                difference = abs((alternative["angle"] - result["angle"] + 180) % 360 - 180)
                if confidence_ratio >= float(cfg["candidate_ambiguity_ratio"]) and difference >= float(cfg["candidate_angle_difference_degrees"]):
                    result["metrics"]["alternative_angle"] = alternative["angle"]
                    result["metrics"]["alternative_confidence_ratio"] = confidence_ratio
                    result["success"] = False
                    result["reason"] = "needle_candidates_ambiguous"
                    result["angle"] = None
                    break
        return result
