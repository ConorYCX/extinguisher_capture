"""HSV color masks using the user's tuner JSON, without competing thresholds."""
from __future__ import annotations

from dataclasses import dataclass
import json
from pathlib import Path

import cv2
import numpy as np


GREEN_GEOMETRY_DEFAULTS = {
    'minimum_connected_fraction': 0.80,
    'minimum_radial_support': 0.65,
    'minimum_radial_run_fraction': 0.16,
}


@dataclass(frozen=True, slots=True)
class Arc:
    start: float
    end: float
    length: float

    def as_list(self):
        return [round(self.start % 360, 1), round(self.end % 360, 1)]

    def contains(self, angle: float) -> bool:
        return (angle - self.start) % 360 <= self.length - 1


def circular_smooth(values, width):
    if width < 1 or width % 2 == 0:
        raise ValueError('smoothing width must be positive and odd')
    if width == 1:
        return np.asarray(values).copy()
    margin = width // 2
    return np.convolve(np.pad(values, (margin, margin), mode='wrap'),
                       np.ones(width) / width, mode='valid')


def mask_to_arcs(mask, minimum_length=1):
    values = np.asarray(mask, dtype=bool).reshape(-1)
    if values.size != 360:
        raise ValueError('angular mask must contain 360 values')
    if not values.any():
        return []
    if values.all():
        return [Arc(0., 359., 360.)]
    zero = int(np.flatnonzero(~values)[0])
    rolled = np.roll(values.astype(np.int8), -zero)
    changes = np.diff(np.r_[0, rolled, 0])
    arcs = []
    for start, stop in zip(np.flatnonzero(changes == 1), np.flatnonzero(changes == -1)):
        length = int(stop - start)
        absolute = int((start + zero) % 360)
        if length >= minimum_length:
            arcs.append(Arc(float(absolute), float(absolute + length - 1), float(length)))
    return arcs


def _hue_range(hue, low, high):
    return ((hue >= low) & (hue <= high)) if low <= high else ((hue >= low) | (hue <= high))


def load_thresholds(path: Path):
    settings = json.loads(path.read_text(encoding='utf-8'))
    if settings.get('format') != 'standalone-hsv-tuner-v1':
        raise ValueError('unsupported HSV threshold format')
    for name in ('red', 'yellow', 'green'):
        color = settings['colors'][name]
        for channel, maximum in (('h', 179), ('s', 255), ('v', 255)):
            for bound in ('min', 'max'):
                value = color[f'{channel}_{bound}']
                if type(value) is not int or not 0 <= value <= maximum:
                    raise ValueError(f'invalid {name} {channel}_{bound}')
        if color['s_min'] > color['s_max'] or color['v_min'] > color['v_max']:
            raise ValueError('invalid S/V interval')
        if type(color['h2_enabled']) is not bool:
            raise ValueError('invalid second hue switch')
        for key in ('h2_min', 'h2_max'):
            if type(color[key]) is not int or not 0 <= color[key] <= 179:
                raise ValueError('invalid second hue interval')
    prep = settings['preprocess']
    if type(prep['clahe']) is not bool:
        raise ValueError('invalid CLAHE switch')
    for key, maximum in (('saturation_percent', 250), ('value_percent', 250), ('morph_radius', 5)):
        if type(prep[key]) is not int or not 0 <= prep[key] <= maximum:
            raise ValueError(f'invalid {key}')
    return settings


def preprocess(image, settings):
    """Same pixel operations and order as color_threshold_tuner.py."""
    cfg = settings['preprocess']
    working = image.copy()
    if cfg['clahe']:
        lab = cv2.cvtColor(working, cv2.COLOR_BGR2LAB)
        lab[:, :, 0] = cv2.createCLAHE(2.0, (8, 8)).apply(lab[:, :, 0])
        working = cv2.cvtColor(lab, cv2.COLOR_LAB2BGR)
    if cfg['saturation_percent'] != 100 or cfg['value_percent'] != 100:
        hsv = cv2.cvtColor(working, cv2.COLOR_BGR2HSV)
        for channel, key in ((1, 'saturation_percent'), (2, 'value_percent')):
            hsv[:, :, channel] = np.clip(hsv[:, :, channel].astype(np.float32)
                                       * cfg[key] / 100, 0, 255).astype(np.uint8)
        working = cv2.cvtColor(hsv, cv2.COLOR_HSV2BGR)
    return working


def color_masks(image, settings):
    hue, sat, val = cv2.split(cv2.cvtColor(image, cv2.COLOR_BGR2HSV))
    masks = {}
    radius = settings['preprocess']['morph_radius']
    for name in ('red', 'yellow', 'green'):
        cfg = settings['colors'][name]
        mask = _hue_range(hue, cfg['h_min'], cfg['h_max'])
        if cfg['h2_enabled']:
            mask |= _hue_range(hue, cfg['h2_min'], cfg['h2_max'])
        mask &= ((sat >= cfg['s_min']) & (sat <= cfg['s_max'])
                 & (val >= cfg['v_min']) & (val <= cfg['v_max']))
        if radius:
            kernel = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * radius + 1,) * 2)
            mask = cv2.morphologyEx(mask.astype(np.uint8), cv2.MORPH_OPEN, kernel) > 0
        masks[name] = mask
    return masks


def sampling_grid(shape, prior):
    height, width = shape
    center = (float(prior['center_x']) * width, float(prior['center_y']) * height)
    base = min(width, height) * float(prior['base_radius_fraction'])
    yy, xx = np.indices((height, width))
    radius = np.hypot(xx - center[0], yy - center[1])
    ring = ((radius >= prior['ring_inner_fraction'] * base)
            & (radius <= prior['ring_outer_fraction'] * base))
    angles = np.degrees(np.arctan2(yy - center[1], xx - center[0])) % 360
    return angles, ring


def validate_geometry(prior, config):
    values = list(prior.values()) + list(config.values())
    if not all(isinstance(value, (int, float)) and np.isfinite(value) for value in values):
        raise ValueError('color geometry parameters must be finite numbers')
    if not (0 < prior['center_x'] < 1 and 0 < prior['center_y'] < 1
            and 0 < prior['base_radius_fraction'] <= .5
            and 0 <= prior['ring_inner_fraction'] < prior['ring_outer_fraction'] <= 1):
        raise ValueError('invalid color sampling prior')
    for name in ('smooth_width', 'minimum_arc_degrees', 'maximum_arc_degrees', 'bridge_gap_degrees', 'minimum_pixels'):
        if type(config[name]) is not int:
            raise ValueError(f'{name} must be an integer')
    if not (1 <= config['smooth_width'] <= 359 and config['smooth_width'] % 2 == 1
            and 1 <= config['minimum_arc_degrees'] <= config['maximum_arc_degrees'] < 360
            and 0 <= config['bridge_gap_degrees'] < config['minimum_arc_degrees']
            and config['minimum_pixels'] >= 1):
        raise ValueError('invalid color angular parameters')
    for name in ('minimum_profile', 'peak_ratio', 'minimum_mean_coverage', 'ambiguity_ratio'):
        if not 0 < config[name] <= 1:
            raise ValueError(f'{name} must be in (0, 1]')
    for name, default in GREEN_GEOMETRY_DEFAULTS.items():
        value = config.get(name, default)
        if not isinstance(value, (int, float)) or not np.isfinite(value) or not 0 < value <= 1:
            raise ValueError(f'{name} must be in (0, 1]')


def _radial_band_support(mask, angles, ring, prior, config):
    """Check for a filled radial strip, rather than separated thin text edges.

    The existing YOLO-relative annulus is split into 12 radial cells per degree.
    Use a five-degree neighborhood to tolerate pixel sampling and dial markings.
    This is a geometric gate, not a circle fit or a weighted quality score.
    """
    height, width = mask.shape
    yy, xx = np.indices(mask.shape)
    radius = np.hypot(xx - width * prior['center_x'], yy - height * prior['center_y'])
    base = min(height, width) * prior['base_radius_fraction']
    inner = prior['ring_inner_fraction'] * base
    thickness = (prior['ring_outer_fraction'] - prior['ring_inner_fraction']) * base
    radial_bins = 12
    rb = np.clip(((radius[ring] - inner) / thickness * radial_bins).astype(int), 0, radial_bins-1)
    cells = angles[ring].astype(int) * radial_bins + rb
    denominator = np.bincount(cells, minlength=360*radial_bins).reshape(360, radial_bins)
    numerator = np.bincount(cells, weights=mask[ring], minlength=360*radial_bins).reshape(360, radial_bins)
    denominator = sum(np.roll(denominator, shift, axis=0) for shift in range(-2, 3))
    numerator = sum(np.roll(numerator, shift, axis=0) for shift in range(-2, 3))
    dense = (numerator / np.maximum(1, denominator) >= .5) & (denominator > 0)
    longest = np.zeros(360, dtype=int)
    current = np.zeros(360, dtype=int)
    for column in dense.T:
        current = np.where(column, current+1, 0)
        longest = np.maximum(longest, current)
    return longest / radial_bins >= config.get('minimum_radial_run_fraction',
                                               GREEN_GEOMETRY_DEFAULTS['minimum_radial_run_fraction'])


def _green_shape(selected, indices, radial_support, config):
    # A real green band may be split in two by the needle. Most matching pixels
    # must still belong to those coherent pieces, not scattered characters.
    _, _, stats, _ = cv2.connectedComponentsWithStats(selected.astype(np.uint8), connectivity=8)
    areas = np.sort(stats[1:, cv2.CC_STAT_AREA])
    connected = float(areas[-2:].sum() / max(1, int(selected.sum())))
    radial = float(radial_support[indices].mean())
    if connected < config.get('minimum_connected_fraction', GREEN_GEOMETRY_DEFAULTS['minimum_connected_fraction']):
        reason = 'green_zone_fragmented'
    elif radial < config.get('minimum_radial_support', GREEN_GEOMETRY_DEFAULTS['minimum_radial_support']):
        reason = 'green_zone_radial_inconsistent'
    else:
        reason = 'ok'
    return {'connected_fraction': connected, 'radial_support_fraction': radial,
            'shape_valid': reason == 'ok', 'shape_reason': reason}


def analyze_colors(roi, settings, prior, config):
    working = preprocess(roi, settings)
    masks = color_masks(working, settings)
    angles, ring = sampling_grid(roi.shape[:2], prior)
    bins = angles[ring].astype(np.int16)
    denominator = np.maximum(1, np.bincount(bins, minlength=360))
    profiles, arcs, zone_masks = {}, {}, {}
    qualities = {}
    diagnostic = {}
    for name, mask in masks.items():
        radial_support = _radial_band_support(mask, angles, ring, prior, config) if name == 'green' else None
        profile = np.bincount(bins, weights=mask[ring].astype(float), minlength=360) / denominator
        profile = circular_smooth(profile, int(config['smooth_width']))
        peak = float(profile.max())
        threshold = max(float(config['minimum_profile']), peak * config['peak_ratio'])
        support = profile >= threshold
        # Close only short angular gaps, including gaps crossing zero degrees.
        for gap in mask_to_arcs(~support):
            if gap.length <= config['bridge_gap_degrees']:
                support[np.arange(int(gap.start), int(gap.end) + 1) % 360] = True
        candidates = [a for a in mask_to_arcs(support, config['minimum_arc_degrees'])
                      if a.length <= config['maximum_arc_degrees']]
        def evidence(arc):
            indices = np.arange(int(arc.start), int(arc.end) + 1) % 360
            selected = mask & ring & (((angles - arc.start) % 360) <= arc.length - 1)
            item = {'interval': arc.as_list(), 'mean_coverage': float(profile[indices].mean()),
                    'pixels': int(selected.sum()), 'length': arc.length}
            if name == 'green':
                item.update(_green_shape(selected, indices, radial_support, config))
            return item
        summaries = [(arc, evidence(arc)) for arc in candidates]
        # Rank direct angular evidence, not a weighted synthetic quality score.
        # A long sparse text reflection cannot outrank a dense real color band.
        summaries.sort(key=lambda item: item[1]['mean_coverage'], reverse=True)
        eligible = [(arc, item) for arc, item in summaries if name != 'green' or (
            item['shape_valid'] and item['pixels'] >= config['minimum_pixels']
            and item['mean_coverage'] >= config['minimum_mean_coverage'])]
        candidates = [arc for arc, _ in eligible]
        # Preserve a rejected candidate for diagnostics, but never use it as
        # valid green. An invalid strongest blob cannot hide a valid other arc.
        if not candidates and summaries:
            candidates = [summaries[0][0]]
        best = candidates[0] if candidates else None
        quality = 0.
        selected = np.zeros_like(mask)
        if best:
            selected = mask & ring & (((angles - best.start) % 360) <= best.length - 1)
            quality = float(profile[np.arange(int(best.start), int(best.end) + 1) % 360].mean())
            arcs[name] = best
        profiles[name], zone_masks[name], qualities[name] = profile, selected, quality
        selected_ring = ring & (((angles - best.start) % 360) <= best.length - 1) if best else np.zeros_like(ring)
        ring_pixels = int(selected_ring.sum())
        diagnostic[name] = {'peak': peak, 'threshold': threshold,
                            'candidate_count': len(summaries),
                            'eligible_candidate_count': len(eligible),
                            'selected_pixels': int(selected.sum()),
                            'selected_ring_pixels': ring_pixels,
                            'pixel_coverage': float(selected.sum() / max(1, ring_pixels)),
                            'mean_coverage': quality,
                            'candidates': [item for _, item in summaries],
                            'runner_up_ratio': eligible[1][1]['mean_coverage'] / max(1e-9, quality) if len(eligible) > 1 else 0.}
        if name == 'green' and best:
            best_evidence = next(item for arc, item in summaries if arc is best)
            diagnostic[name].update({key: best_evidence[key] for key in (
                'connected_fraction', 'radial_support_fraction', 'shape_valid', 'shape_reason')})
        if name == 'green':
            diagnostic[name]['geometry_thresholds'] = {
                key: config.get(key, default) for key, default in GREEN_GEOMETRY_DEFAULTS.items()}
            diagnostic[name]['radial_sampling'] = {
                'bins': 12, 'angular_neighborhood_degrees': 5, 'minimum_cell_occupancy': .5}
    green = diagnostic['green']
    if 'green' not in arcs:
        reason = 'green_zone_not_found'
    elif green['selected_pixels'] < config['minimum_pixels'] or qualities['green'] < config['minimum_mean_coverage']:
        reason = 'green_zone_weak'
    elif not green['shape_valid']:
        reason = green['shape_reason']
    elif green['runner_up_ratio'] >= config['ambiguity_ratio']:
        reason = 'green_zone_ambiguous'
    else:
        reason = 'ok'
    return {'image': working, 'masks': masks, 'zone_masks': zone_masks,
            'combined_mask': np.logical_or.reduce(list(masks.values())),
            'sampling_mask': ring, 'profiles': profiles, 'arcs': arcs,
            'color_quality': qualities, 'diagnostic': diagnostic,
            'green_valid': reason == 'ok', 'reason': reason}


def analyze_color_rules(roi, rules, prior, config, debug=False):
    """Evaluate every configured rule, then select by declared priority."""
    analyses = []
    summaries = []
    for rule in rules:
        item = analyze_colors(roi, rule['settings'], prior, config)
        analyses.append(item)
        green = item['arcs'].get('green')
        summaries.append({'name': rule['name'], 'family': rule.get('family', 'unspecified'),
            'priority': len(summaries) + 1, 'valid': item['green_valid'],
            'reason': item['reason'], 'green_interval': green.as_list() if green else None,
            'diagnostic': item['diagnostic']['green'], 'thresholds_sha256': rule['sha256'],
            'calibration': rule['settings'].get('calibration', 'user_tuned')})
    selected = next((i for i, item in enumerate(analyses) if item['green_valid']), None)
    # Keep the highest-priority failed attempt visible for debugging. Never use
    # its candidate interval for an automatic classification.
    index = selected if selected is not None else 0
    chosen = analyses[index]
    if debug:
        chosen['rule_debug'] = {rule['name']: {'image': item['image'],
            'mask': item['masks']['green'], 'zone_mask': item['zone_masks']['green'],
            'green_valid': item['green_valid']} for rule, item in zip(rules, analyses)}
    return chosen, summaries, rules[index], selected is not None
