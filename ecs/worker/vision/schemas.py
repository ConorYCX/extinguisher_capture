from __future__ import annotations

from dataclasses import asdict, dataclass, field
import math
from typing import Any, Literal

from .reasons import explain


Classification = Literal["normal", "abnormal", "review"]


@dataclass(slots=True)
class GaugeResult:
    """Result contract compatible with deploy/ecs/web/classify_batch.php."""

    classification: Classification
    confidence: float
    readability: float
    needle_angle: float | None
    green_interval: list[float] | None
    model_version: str
    reason: str
    zone: str | None = None
    gauge_bbox: list[int] | None = None
    green_bbox: list[int] | None = None
    green_centerline: list[list[float]] = field(default_factory=list)
    color_intervals: dict[str, list[float]] = field(default_factory=dict)
    yolo_confidence: float = 0.0
    color_quality: dict[str, float] = field(default_factory=dict)
    preprocess_variant: str | None = None
    needle_bbox: list[int] | None = None
    needle_line: list[list[float]] | None = None
    needle_tip: list[float] | None = None
    needle_confidence: float = 0.0
    needle_quality: float = 0.0
    needle_model: str | None = None
    thresholds_sha256: str | None = None
    color_rule: str | None = None
    color_rule_results: list[dict] = field(default_factory=list)
    reasons: list[str] = field(default_factory=list)
    reason_text: str = ''
    measurement_details: dict = field(default_factory=dict)
    dial_background: dict = field(default_factory=dict)

    def __post_init__(self) -> None:
        if self.classification not in {"normal", "abnormal", "review"}:
            raise ValueError("invalid classification")
        self.reasons = list(dict.fromkeys(self.reasons or self.reason.split(',')))
        self.reason_text = self.reason_text or explain(self.reasons)
        self.measurement_details.setdefault('confidence_definition',
            'minimum_green_and_valid_needle_yolo_scores_not_classification_probability')
        self.measurement_details.setdefault('readability_definition', 'binary_auto_readable_v1')
        self.confidence = _unit(self.confidence, "confidence")
        self.readability = _unit(self.readability, "readability")
        self.yolo_confidence = _unit(self.yolo_confidence, "yolo_confidence")
        self.needle_confidence = _unit(self.needle_confidence, "needle_confidence")
        self.needle_quality = _unit(self.needle_quality, "needle_quality")
        if self.needle_angle is not None:
            if not math.isfinite(float(self.needle_angle)):
                raise ValueError('needle angle must be finite')
            self.needle_angle = float(self.needle_angle) % 360.0
        self.color_intervals = dict(self.color_intervals or {})
        self.color_quality = {
            str(name): _unit(value, f"color_quality[{name}]")
            for name, value in (self.color_quality or {}).items()
        }

    def to_dict(self) -> dict[str, Any]:
        return asdict(self)

    @classmethod
    def review(cls, reason: str, model_version: str = "gauge-route1-v3.0.0") -> "GaugeResult":
        return cls(
            classification="review",
            confidence=0.0,
            readability=0.0,
            needle_angle=None,
            green_interval=None,
            model_version=model_version,
            reason=reason,
        )


def _unit(value: float, name: str) -> float:
    value = float(value)
    if not 0.0 <= value <= 1.0:
        raise ValueError(f"{name} must be between 0 and 1")
    return value
