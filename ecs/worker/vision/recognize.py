from __future__ import annotations

from pathlib import Path
from threading import RLock
from urllib.parse import urlparse

import cv2
import numpy as np
import requests

from .reader import GaugeReader
from .paired import make_reader
from .schemas import GaugeResult


_READER: GaugeReader | None = None
_READER_LOCK = RLock()


def _reader() -> GaugeReader:
    global _READER
    if _READER is None:
        _READER = make_reader()
    return _READER


def recognize_gauge(image: np.ndarray, *, include_annotation: bool = False) -> dict:
    # The singleton's selected ROI mask belongs to this read, so retain the
    # lock until rendering finishes if the facade is called from web threads.
    with _READER_LOCK:
        reader = _reader()
        result = reader.read(image).to_dict()
        if (include_annotation and isinstance(image, np.ndarray) and image.ndim == 3
                and image.shape[2] == 3 and image.dtype == np.uint8 and image.size):
            from .visualize import encode_annotation
            try:
                result['annotation_jpeg_base64'] = encode_annotation(image, result, **reader.annotation)
            except (ValueError, cv2.error):
                # An optional illustration failure must not replace a valid
                # recognition result with an unrelated worker fallback.
                result['annotation_error'] = 'annotation_render_failed'
        return result


def recognize_gauge_from_file(path: str | Path, *, include_annotation: bool = False) -> dict:
    path = Path(path)
    try:
        data = np.fromfile(str(path), dtype=np.uint8)
    except OSError:
        return GaugeResult.review("image_read_error", _reader().version).to_dict()
    image = cv2.imdecode(data, cv2.IMREAD_COLOR) if data.size else None
    if image is None:
        return GaugeResult.review("image_decode_error", _reader().version).to_dict()
    return recognize_gauge(image, include_annotation=include_annotation)


def recognize_gauge_from_url(url: str, timeout: tuple[float, float] = (5.0, 20.0),
                             *, include_annotation: bool = True) -> dict:
    parsed = urlparse(url)
    if parsed.scheme not in {"http", "https"}:
        return GaugeResult.review("unsupported_image_url", _reader().version).to_dict()
    try:
        response = requests.get(url, timeout=timeout, allow_redirects=True)
        response.raise_for_status()
        if len(response.content) > 20 * 1024 * 1024:
            return GaugeResult.review("image_too_large", _reader().version).to_dict()
        image = cv2.imdecode(np.frombuffer(response.content, dtype=np.uint8), cv2.IMREAD_COLOR)
    except requests.RequestException:
        return GaugeResult.review("image_download_error", _reader().version).to_dict()
    if image is None:
        return GaugeResult.review("image_decode_error", _reader().version).to_dict()
    return recognize_gauge(image, include_annotation=include_annotation)
