"""ECS-compatible YOLO green-region and two-route needle recognition interfaces."""

from .recognize import recognize_gauge, recognize_gauge_from_file, recognize_gauge_from_url
from .schemas import GaugeResult

__all__ = [
    "GaugeResult",
    "recognize_gauge",
    "recognize_gauge_from_file",
    "recognize_gauge_from_url",
]
