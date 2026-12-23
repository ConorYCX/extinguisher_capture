from __future__ import annotations

import math
import base64
import binascii
import json
import os
import sys
import time
import traceback
from pathlib import Path
from typing import Any

import requests

PROJECT_ROOT = Path(__file__).resolve().parents[1]
if str(PROJECT_ROOT) not in sys.path:
    sys.path.insert(0, str(PROJECT_ROOT))

from vision.recognize import recognize_gauge_from_url

# Worker 只通过本机 Web 接口领取和提交任务，避免将管理接口暴露给公网。
SERVER = os.environ.get("FIRECODE_SERVER_URL", "http://127.0.0.1").rstrip("/")
BATCH_SIZE = max(1, min(int(os.environ.get("FIRECODE_BATCH_SIZE", "1")), 20))
SLEEP_IDLE = float(os.environ.get("FIRECODE_SLEEP_IDLE", "30"))
SLEEP_BUSY = float(os.environ.get("FIRECODE_SLEEP_BUSY", "2"))
STOP_FLAG_FILE = Path(__file__).with_name("logs") / "detect_stop.flag"


def check_stop_flag() -> bool:
    """供运维脚本请求当前轮询进程在本批任务结束后退出。"""
    return STOP_FLAG_FILE.exists()


def clear_stop_flag() -> None:
    if STOP_FLAG_FILE.exists():
        STOP_FLAG_FILE.unlink()


def review_result(reason: str) -> dict[str, Any]:
    """识别器异常时返回可安全人工复核的标准结果。"""
    return {
        "classification": "review",
        "confidence": 0.0,
        "readability": 0.0,
        "needle_angle": None,
        "green_interval": None,
        "model_version": "worker-fallback-v1",
        "reason": reason,
        "reason_text": "识别程序出错，需要人工复核。",
        "reasons": [reason],
        "measurement_details": {"readability_definition": "binary_auto_readable_v1",
            "confidence_definition": "minimum_green_and_valid_needle_yolo_scores_not_classification_probability"},
        "dial_background": {},
        "annotation_jpeg_base64": None,
    }


def normalize_result(value: Any) -> dict[str, Any]:
    """校验识别器输出，阻止无效数值或过长文本写入数据库。"""
    if not isinstance(value, dict):
        raise ValueError("recognizer returned a non-object result")
    if value.get("classification") not in {"normal", "abnormal", "review"}:
        raise ValueError("invalid classification")
    normalized = dict(value)
    for name in ("confidence", "readability"):
        number = float(normalized.get(name, 0.0))
        if not math.isfinite(number) or not 0.0 <= number <= 1.0:
            raise ValueError(f"invalid {name}")
        normalized[name] = number
    if normalized.get("needle_angle") is not None:
        angle = float(normalized["needle_angle"])
        if not math.isfinite(angle):
            raise ValueError("invalid needle_angle")
        normalized["needle_angle"] = angle % 360.0
    interval = normalized.get("green_interval")
    if interval is not None:
        if not isinstance(interval, list) or len(interval) != 2:
            raise ValueError("invalid green_interval")
        angles = [float(interval[0]), float(interval[1])]
        if not all(math.isfinite(angle) for angle in angles):
            raise ValueError("invalid green_interval")
        normalized["green_interval"] = [angle % 360.0 for angle in angles]
    for name, maximum in (("model_version", 100), ("reason", 200)):
        text = normalized.get(name)
        if not isinstance(text, str) or not text or len(text) > maximum:
            raise ValueError(f"invalid {name}")
    text = normalized.get("reason_text")
    if text is not None and (not isinstance(text, str) or len(text.encode("utf-8")) > 4096):
        raise ValueError("invalid reason_text")
    reasons = normalized.get("reasons")
    if reasons is not None and (not isinstance(reasons, list) or len(reasons) > 32
            or any(not isinstance(reason, str) or not reason or len(reason.encode('utf-8')) > 200 for reason in reasons)):
        raise ValueError("invalid reasons")
    for name, limit in (("measurement_details", 131072), ("dial_background", 8192)):
        details = normalized.get(name)
        if details is not None:
            if not isinstance(details, dict):
                raise ValueError(f"invalid {name}")
            encoded = json.dumps(details, ensure_ascii=False, allow_nan=False).encode('utf-8')
            if len(encoded) > limit:
                raise ValueError(f"{name} too large")
    annotation = normalized.get("annotation_jpeg_base64")
    if annotation:
        if not isinstance(annotation, str) or len(annotation) > 2796204:
            raise ValueError("annotation too large")
        try:
            image_bytes = base64.b64decode(annotation, validate=True)
        except (ValueError, binascii.Error) as exc:
            raise ValueError("invalid annotation base64") from exc
        if len(image_bytes) > 2097152 or not image_bytes.startswith(b'\xff\xd8'):
            raise ValueError("invalid annotation JPEG")
    json.dumps(normalized, ensure_ascii=False, allow_nan=False)
    return normalized


def recognize(image_url: str) -> dict[str, Any]:
    try:
        return normalize_result(recognize_gauge_from_url(image_url))
    except Exception:
        traceback.print_exc()
        return review_result("recognition_error")


def fetch_batch(session: requests.Session) -> list[dict[str, Any]]:
    """领取一批带租约令牌的待识别图片，防止多个 Worker 重复处理。"""
    response = session.get(
        f"{SERVER}/get_pending_images.php",
        params={"limit": BATCH_SIZE},
        timeout=(5, 30),
    )
    response.raise_for_status()
    payload = response.json()
    if payload.get("code") != "OK" or not isinstance(payload.get("data"), list):
        raise RuntimeError(f"claim failed: {payload.get('message', 'invalid response')}")
    return payload["data"]


def _submit_chunk(session: requests.Session, results: list[dict[str, Any]]) -> dict[str, Any]:
    """回写识别结果；网络或服务端短暂失败时指数退避重试。"""
    last_error: Exception | None = None
    for attempt in range(3):
        try:
            response = session.post(
                f"{SERVER}/classify_batch.php",
                data=json.dumps({"classifications": results}, ensure_ascii=False, allow_nan=False).encode('utf-8'),
                headers={"Content-Type": "application/json"},
                timeout=(5, 60),
            )
            response.raise_for_status()
            payload = response.json()
            if payload.get("code") != "OK" or payload.get("data", {}).get("error", 0):
                raise RuntimeError(f"submit failed: {payload}")
            return payload
        except (requests.RequestException, ValueError, RuntimeError) as exc:
            last_error = exc
            if attempt < 2:
                time.sleep(2**attempt)
    raise RuntimeError("classification submission failed after retries") from last_error


def submit_batch(session: requests.Session, results: list[dict[str, Any]]) -> dict[str, Any]:
    """Split annotated results so each request stays below the 16 MiB API limit."""
    chunks, chunk = [], []
    for result in results:
        candidate = chunk + [result]
        size = len(json.dumps({'classifications': candidate}, ensure_ascii=False, allow_nan=False).encode('utf-8'))
        if size > 12 * 1024 * 1024 and chunk:
            chunks.append(chunk)
            chunk = [result]
        else:
            chunk = candidate
    if chunk:
        chunks.append(chunk)
    replies = [_submit_chunk(session, items)['data'] for items in chunks]
    return {'code': 'OK', 'data': {
        'success': sum(int(reply.get('success', 0)) for reply in replies),
        'error': sum(int(reply.get('error', 0)) for reply in replies),
        'results': [result for reply in replies for result in reply.get('results', [])],
    }}


def detection_enabled(session: requests.Session) -> bool:
    response=session.get(f'{SERVER}/worker_control.php',timeout=(5,10))
    response.raise_for_status()
    payload=response.json()
    if payload.get('code')!='OK' or type(payload.get('data',{}).get('enabled')) is not bool:
        raise RuntimeError('invalid detection control response')
    return payload['data']['enabled']


def interruptible_delay(session: requests.Session, seconds: float) -> None:
    deadline=time.monotonic()+max(0,seconds)
    while not check_stop_flag() and time.monotonic()<deadline:
        time.sleep(min(2,max(0,deadline-time.monotonic())))


def run() -> None:
    """持续执行“领取、识别、提交”的异步处理循环。"""
    clear_stop_flag()
    print(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] 检测程序已启动，服务端={SERVER}")
    with requests.Session() as session:
        session.trust_env = False
        if os.environ.get("FIRECODE_SERVER_HOST"):
            session.headers["Host"] = os.environ["FIRECODE_SERVER_HOST"]
        while not check_stop_flag():
            try:
                if not detection_enabled(session):
                    interruptible_delay(session,2)
                    continue
                images = fetch_batch(session)
                if not images:
                    interruptible_delay(session,min(SLEEP_IDLE,5))
                    continue
                results: list[dict[str, Any]] = []
                for image_index,image in enumerate(images):
                    if check_stop_flag() or not detection_enabled(session):
                        unused=[{'id':int(item['id']),'lease_token':item['lease_token']} for item in images[image_index:] if item.get('id') and item.get('lease_token')]
                        if unused:
                            released=session.post(f'{SERVER}/worker_control.php',json={'action':'release','leases':unused},timeout=(5,10))
                            released.raise_for_status()
                            if released.json().get('code')!='OK':raise RuntimeError('Could not release paused leases')
                        break
                    image_id = image.get("id")
                    lease_token = image.get("lease_token")
                    image_url = image.get("image_url")
                    if not image_id or not lease_token or not isinstance(image_url, str):
                        print("领取响应缺少 id、lease_token 或 image_url，跳过该项")
                        continue
                    result = recognize(image_url)
                    results.append({"image_id": image_id, "lease_token": lease_token, **result})
                    print(
                        f"ID={image_id} result={result['classification']} "
                        f"reason={result['reason']} confidence={result['confidence']:.3f}"
                    )
                if results:
                    payload = submit_batch(session, results)
                    print(f"提交完成: {payload['data']}")
            except Exception as exc:
                print(f"主循环异常: {exc}")
                traceback.print_exc()
            if not check_stop_flag():
                interruptible_delay(session,SLEEP_BUSY)
    clear_stop_flag()
    print(f"[{time.strftime('%Y-%m-%d %H:%M:%S')}] 检测程序已正常退出")


if __name__ == "__main__":
    run()
