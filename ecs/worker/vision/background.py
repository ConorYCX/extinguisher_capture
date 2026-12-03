"""Estimate dial substrate from binary HSV masks inside the gauge ROI only."""
from __future__ import annotations

import cv2
import numpy as np

from .color import preprocess


DEFAULTS = {
    # Exclude the hub, outer scale band, casing and everything outside the ROI.
    'core_inner_fraction': 0.50, 'core_outer_fraction': 0.80,
    'minimum_fraction': 0.18, 'minimum_lead': 0.08,
    'angular_bins': 36, 'minimum_bin_fraction': 0.20,
    'minimum_angular_coverage': 0.50, 'minimum_angular_lead': 0.08,
    'unknown_preferred_family': 'white',
    'preprocess': {'saturation_percent': 100, 'value_percent': 100, 'clahe': False},
    'blue': {'h_min': 80, 'h_max': 140, 's_min': 35, 's_max': 255,
             'v_min': 45, 'v_max': 255},
    'white': {'h_min': 0, 'h_max': 179, 's_min': 0, 's_max': 45,
              'v_min': 120, 'v_max': 255},
}


def validate_background(config):
    config = _settings(config)
    for key in ('core_inner_fraction', 'core_outer_fraction', 'minimum_fraction', 'minimum_lead',
                'minimum_bin_fraction', 'minimum_angular_coverage', 'minimum_angular_lead'):
        value = config[key]
        if not isinstance(value, (float, int)) or not np.isfinite(value) or not 0 <= value <= 1:
            raise ValueError(f'invalid background {key}')
    if config['core_inner_fraction'] >= config['core_outer_fraction']:
        raise ValueError('background core inner radius must be smaller than outer radius')
    if (type(config['angular_bins']) is not int or config['angular_bins'] < 4
            or config['angular_bins'] > 360 or 360 % config['angular_bins']):
        raise ValueError('background angular_bins must divide 360 and be in [4, 360]')
    if config['minimum_bin_fraction'] <= 0:
        raise ValueError('background minimum_bin_fraction must be positive')
    if (not isinstance(config['unknown_preferred_family'], str)
            or not config['unknown_preferred_family'].strip()):
        raise ValueError('background unknown_preferred_family must be a nonempty string')
    prep = config['preprocess']
    if type(prep['clahe']) is not bool:
        raise ValueError('background CLAHE switch must be boolean')
    for key in ('saturation_percent', 'value_percent'):
        if type(prep[key]) is not int or not 0 <= prep[key] <= 250:
            raise ValueError(f'invalid background {key}')
    for name in ('blue', 'white'):
        bounds = config[name]
        for channel, maximum in (('h', 179), ('s', 255), ('v', 255)):
            lo, hi = bounds[f'{channel}_min'], bounds[f'{channel}_max']
            if type(lo) is not int or type(hi) is not int or not 0 <= lo <= hi <= maximum:
                raise ValueError(f'invalid background {name} {channel} range')


def _settings(config):
    values = dict(DEFAULTS, **(config or {}))
    values['preprocess'] = dict(DEFAULTS['preprocess'], **values['preprocess'])
    return values


def detect_background(roi, prior, config=None, *, debug=False):
    """Return blue/white/unknown, observed fractions and optional binary masks.

    Preprocess only the substrate branch with the tuner's pixel operations.
    Compete using exclusive color evidence: overlapping HSV matches count for
    neither family. Broad angular support is required in addition to pixel area.
    No circle fit or weighted score. Unknown uses the configured fallback
    family for ordering without being promoted to a confirmed substrate.
    """
    cfg = _settings(config)
    validate_background(cfg)
    height, width = roi.shape[:2]
    yy, xx = np.indices((height, width))
    radius = np.hypot(xx - width * prior['center_x'], yy - height * prior['center_y'])
    base = min(height, width) * prior['base_radius_fraction']
    core = ((radius >= base * cfg['core_inner_fraction'])
            & (radius <= base * cfg['core_outer_fraction']))
    working = preprocess(roi, {'preprocess': cfg['preprocess']})
    hsv = cv2.cvtColor(working, cv2.COLOR_BGR2HSV)
    raw_masks = {}
    for name in ('blue', 'white'):
        bounds = cfg[name]
        low = np.array([bounds[f'{c}_min'] for c in ('h', 's', 'v')], np.uint8)
        high = np.array([bounds[f'{c}_max'] for c in ('h', 's', 'v')], np.uint8)
        raw_masks[name] = (cv2.inRange(hsv, low, high) > 0) & core
    overlap = raw_masks['blue'] & raw_masks['white']
    masks = {name: mask & ~overlap for name, mask in raw_masks.items()}
    total = int(core.sum())
    fractions = {name: float(mask.sum() / max(1, total)) for name, mask in masks.items()}
    angle = np.degrees(np.arctan2(yy - height * prior['center_y'],
                                  xx - width * prior['center_x'])) % 360
    bins = np.minimum(cfg['angular_bins'] - 1, (angle[core] * cfg['angular_bins'] / 360).astype(int))
    counts = np.bincount(bins, minlength=cfg['angular_bins'])
    denominator = np.maximum(1, counts)
    profiles = {name: np.bincount(bins, weights=mask[core], minlength=cfg['angular_bins']) / denominator
                for name, mask in masks.items()}
    angular = {name: float(((profile >= cfg['minimum_bin_fraction']) & (counts > 0)).mean())
               for name, profile in profiles.items()}
    eligible = {name: bool(total and fractions[name] >= cfg['minimum_fraction']
                           and angular[name] >= cfg['minimum_angular_coverage']) for name in masks}
    first = max(angular, key=angular.get)
    second = 'white' if first == 'blue' else 'blue'
    angle_lead = angular[first] - angular[second]
    label, reason = 'unknown', 'core_color_insufficient_or_mixed'
    if eligible[first] and angle_lead >= cfg['minimum_angular_lead']:
        label, reason = first, 'dominant_annular_angular_coverage'
    elif angle_lead < cfg['minimum_angular_lead']:
        # Area is a tie-breaker only when circumferential support is similar.
        area_first = max(fractions, key=fractions.get)
        area_second = 'white' if area_first == 'blue' else 'blue'
        if eligible[area_first] and fractions[area_first] - fractions[area_second] >= cfg['minimum_lead']:
            label, reason = area_first, 'similar_angular_coverage_dominant_pixel_area'
    preferred = label if label != 'unknown' else cfg['unknown_preferred_family']
    priority_reason = 'confirmed_background' if label != 'unknown' else 'unknown_configured_family_priority'
    result = {'label': label, 'method': 'core_hsv_annular_coverage_v2',
              'priority_preferred_family': preferred, 'priority_reason': priority_reason,
              'unknown_preferred_family': cfg['unknown_preferred_family'],
              'blue_fraction': fractions['blue'], 'white_fraction': fractions['white'],
              'blue_raw_fraction': float(raw_masks['blue'].sum() / max(1, total)),
              'white_raw_fraction': float(raw_masks['white'].sum() / max(1, total)),
              'overlap_fraction': float(overlap.sum() / max(1, total)),
              'overlap_policy': 'excluded_from_both_families',
              'blue_angular_coverage': angular['blue'], 'white_angular_coverage': angular['white'],
              'angular_lead_fraction': angle_lead, 'angular_bins': cfg['angular_bins'],
              'lead_fraction': abs(fractions['blue'] - fractions['white']), 'core_pixels': total,
              'minimum_fraction': cfg['minimum_fraction'], 'minimum_lead': cfg['minimum_lead'],
              'minimum_bin_fraction': cfg['minimum_bin_fraction'],
              'minimum_angular_coverage': cfg['minimum_angular_coverage'],
              'minimum_angular_lead': cfg['minimum_angular_lead'],
              'profiles': {name: profile.tolist() for name, profile in profiles.items()},
              'eligible': eligible, 'preprocess': dict(cfg['preprocess']),
              'core_inner_fraction': cfg['core_inner_fraction'],
              'core_outer_fraction': cfg['core_outer_fraction'],
              'reason': reason}
    return result, {'core': core, **masks, 'overlap': overlap,
                   'blue_raw': raw_masks['blue'], 'white_raw': raw_masks['white']} if debug else {}


def prioritize_rules(rules, background):
    """Prefer confirmed substrate, otherwise the configured unknown family."""
    preferred = background.get('label')
    if preferred not in ('blue', 'white'):
        preferred = background.get('unknown_preferred_family', 'white')
    return ([rule for rule in rules if rule.get('family') == preferred]
            + [rule for rule in rules if rule.get('family') != preferred])
