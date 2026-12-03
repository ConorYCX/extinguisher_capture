# Portable gauge recognition package

This is the complete vision package shipped by `deploy2/ecs`. The installer
places it at `/opt/firecode-worker/vision`. See `../../README.md` for ECS
commands and the six matching PHP files. Local single-image/folder testing
is provided by the project-level `检测/test` directory.
The public interfaces remain `recognize_gauge`, `recognize_gauge_from_file`, and
`recognize_gauge_from_url`. Models are cached within the reader process.

The stages are YOLO gauge confidence gate, original-resolution ROI, every
configured HSV rule, green interval selection, full-image YOLO needle detection
at confidence >=0.70 and imgsz 960, needle-box mapping into the ROI, Canny edges and
robust line / paired-edge midline fitting, then the green-zone decision.

Every HSV rule runs. Binary HSV masks on a core annulus inside the gauge ROI
estimate blue/white substrate. Substrate-only preprocessing applies V*1.25
using the same operations as the standalone tuner. Green/needle stages retain
their own original inputs. The corresponding rule family takes priority;
unknown substrate always prioritizes the configured family (white by default),
including when weak blue evidence leads. Rules within a family retain config
order, and any number of families/rules is supported. All families can provide
fallback. Only failure of every rule means green is unavailable. Blue is the
exact user threshold snapshot. White uses its separate configurable thresholds.

Substrate masks compete by exclusive evidence: overlapping matches are excluded
from both families. In the 0.50R–0.80R core annulus, 36 angular sectors each need
20% matching pixels to provide support. At least 18% total exclusive pixel area
and 50% angular coverage are required. An angular lead of 8 percentage points
selects a valid family; similar angular coverage uses an area lead of 8 points
as a tie-breaker. Ambiguous or insufficient evidence returns unknown. This is
not circle detection or a weighted shape score. Thresholds are configurable.

Ambiguous or insufficient substrate evidence retains the unknown label.
`dial_background.unknown_preferred_family: white` puts all white rules first;
every configured rule still runs, and other families remain available when
white green-region detection is invalid. This ordering never validates green
or causes review by itself. `priority_preferred_family` and `priority_reason`
explain the ordering. Confirmed blue/white substrate still takes priority.

Green candidates must be inside the existing ROI-relative sampling annulus.
At least 80% of a candidate's matching pixels must belong to its two largest
connected components (allowing a needle to split the band). A filled radial
strip must exist across at least 65% of the candidate's angles. For this check,
the annulus is split into 12 radial cells per degree, pooled across five degrees;
consecutive cells with at least 50% occupancy must span at least 16% of the
annular width. Invalid shapes are excluded before candidate ranking and
ambiguity checks, so a strong reflection cannot hide a weaker valid band.
The remaining candidates retain the existing mean-coverage ranking. Diagnostics
include the measured fractions, thresholds and rejected candidates; these are
geometric gates, not additional confidence scores. Strong perspective, misaligned
YOLO boxes or severely fragmented true bands still need further calibration.

With valid green and needle evidence, the needle inside green is normal and
outside green is abnormal. Boundary cases or invalid evidence require review.
Red and yellow are diagnostic only. There is no circle detection, circle score,
three-color completeness check, or weighted decision score.

Current model `needle_best.pt` is the selected first-round YOLO26n last
checkpoint, SHA256 `9e2657795f5dd601aaccd880e4bef5b313159628ddb71b12b3c8ee83a5508f61`.
It correctly detects one needle at confidence >=0.70 and IoU >=0.50 in 256/296
original images. This includes training images; val is 42/45, test is 40/44.
The v1.0.0 baseline workflow correctly selects a needle box in 243/296 images, with
234 matching boxes also passing the edge fit. Counts do not establish angle
or classification accuracy. The final radial deviation gate is 20 degrees;
the proposal search remains 40 degrees, so rejection never rotates a line.
Only `best.pt` (gauge) and `needle_best.pt` are needed in the production package.
The source project's `检测/stream/outputs/needle_training_validation/`
contains the earlier ordering and small-sample checks. Training and diagnostic
outputs are intentionally outside this deployment package.
The verified runtime uses Ultralytics 8.4.194; install requirements before use.

All weights and HSV files live inside this package and resolve relative to the
configuration file, so the process working directory does not affect them.
Inference writes no diagnostic files. The URL facade returns an in-memory
annotated JPEG as `annotation_jpeg_base64` by default. Array/file facades opt in
with `include_annotation=True`. `visualize.py` is production code; it has no
dependency on the external local test program.

`confidence` is the minimum of the gauge and valid needle detector scores,
or zero if the needle fit is invalid. It is not classification probability.
`readability` is the binary auto-readable flag: one for normal/abnormal with
valid evidence away from the boundary; zero for review. Diagnostic measurements
remain separate in `measurement_details`, with codes and Chinese explanations
in `reason`, `reasons` and `reason_text`.

The matching Worker is `../php/detect.py`; the PHP/DB/UI update is in
`../../web/`. Deploy them together to persist reasons and show result thumbnails.
