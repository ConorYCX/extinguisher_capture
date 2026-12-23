#!/usr/bin/env bash
set -euo pipefail

[[ "${EUID}" -eq 0 ]] || { echo "请以 root 运行。" >&2; exit 1; }
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PACKAGE_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"
WEB_ROOT="${WEB_ROOT:-/www/wwwroot/118.31.169.196}"
WORKER_ROOT="${WORKER_ROOT:-/opt/firecode-worker}"
SERVICE_USER="${SERVICE_USER:-www}"
SERVICE_GROUP="${SERVICE_GROUP:-$SERVICE_USER}"
PYTHON_BIN="${PYTHON_BIN:-python3}"
if [[ -x /www/server/php/82/bin/php ]]; then
    PHP_BIN="${PHP_BIN:-/www/server/php/82/bin/php}"
else
    PHP_BIN="${PHP_BIN:-php}"
fi
WEB_FILES=(audio_camera2.php get_pending_images.php recognition_details.php classify_batch.php migrate_db.php view_data2.php control_store.php worker_control.php device_config_ack.php)
BACKUP_ROOT=""
trap 'echo "安装中断。若服务已停止，请修复后重试；备份目录：${BACKUP_ROOT:-尚未创建}" >&2' ERR

command -v "$PYTHON_BIN" >/dev/null
command -v "$PHP_BIN" >/dev/null
id "$SERVICE_USER" >/dev/null
[[ -d "$WEB_ROOT" ]] || { echo "站点目录不存在：$WEB_ROOT" >&2; exit 1; }
[[ "$WORKER_ROOT" = /* && "$WORKER_ROOT" != / ]] || { echo "Worker 路径必须是绝对目录且不能为 /" >&2; exit 1; }
"$PYTHON_BIN" -c 'import sys; assert sys.version_info >= (3, 10), "需要 Python >=3.10"'
(cd "$PACKAGE_ROOT" && sha256sum -c manifest.sha256)
"$PHP_BIN" -r 'exit(in_array("sqlite", PDO::getAvailableDrivers(), true) ? 0 : 1);'
for name in "${WEB_FILES[@]}"; do
    "$PHP_BIN" -l "$PACKAGE_ROOT/web/$name"
done

systemctl stop firecode-worker 2>/dev/null || {
    if systemctl cat firecode-worker >/dev/null 2>&1; then exit 1; fi
}
BACKUP_ROOT="$(mktemp -d /root/firecode-backup.XXXXXX)"
echo "备份目录：$BACKUP_ROOT"
install -d -m 0700 "$BACKUP_ROOT/web" "$BACKUP_ROOT/database"
for name in "${WEB_FILES[@]}"; do
    if [[ -f "$WEB_ROOT/$name" ]]; then cp -a "$WEB_ROOT/$name" "$BACKUP_ROOT/web/"; fi
done
for path in /etc/default/firecode-worker /etc/systemd/system/firecode-worker.service; do
    if [[ -f "$path" ]]; then cp -a "$path" "$BACKUP_ROOT/"; fi
done
if [[ -f "$WORKER_ROOT/php/detect.py" ]]; then cp -a "$WORKER_ROOT/php/detect.py" "$BACKUP_ROOT/detect.py"; fi
# SQLite backup tolerates device uploads while recognition is stopped.
"$PYTHON_BIN" - "$WEB_ROOT/database" "$BACKUP_ROOT/database" <<'PY'
from pathlib import Path
import sqlite3, sys
source, target = map(Path, sys.argv[1:])
for name in ('audio_camera.db', 'audio_camera_normal.db', 'audio_camera_abnormal.db'):
    path = source / name
    if path.is_file():
        with sqlite3.connect(path.as_uri() + '?mode=ro', uri=True) as original:
            with sqlite3.connect(target / name) as snapshot:
                original.backup(snapshot)
PY

install -d -m 0755 "$WORKER_ROOT/php"
if [[ ! -x "$WORKER_ROOT/.venv/bin/python" ]]; then "$PYTHON_BIN" -m venv "$WORKER_ROOT/.venv"; fi
PY="$WORKER_ROOT/.venv/bin/python"
"$PY" -m pip freeze > "$BACKUP_ROOT/python-requirements.txt"
"$PY" -m pip install --upgrade pip
if ! "$PY" -c 'import torch, torchvision' >/dev/null 2>&1; then
    "$PY" -m pip install torch torchvision --index-url https://download.pytorch.org/whl/cpu
fi
"$PY" -m pip install --upgrade -r "$PACKAGE_ROOT/worker/vision/requirements.txt" 'ultralytics==8.4.194'
# Ultralytics may install GUI OpenCV. Restore one headless cv2 implementation.
"$PY" -m pip uninstall -y opencv-python opencv-contrib-python
"$PY" -m pip install --force-reinstall --no-deps 'opencv-python-headless>=4.10,<6'

if [[ -d "$WORKER_ROOT/vision" ]]; then mv "$WORKER_ROOT/vision" "$BACKUP_ROOT/vision"; fi
cp -a "$PACKAGE_ROOT/worker/vision" "$WORKER_ROOT/vision"
if [[ -d "$WORKER_ROOT/weight" ]]; then mv "$WORKER_ROOT/weight" "$BACKUP_ROOT/weight"; fi
cp -a "$PACKAGE_ROOT/worker/weight" "$WORKER_ROOT/weight"
chmod -R a+rX "$WORKER_ROOT/weight"
chmod -R a+rX "$WORKER_ROOT/vision"
install -o root -g root -m 0644 "$PACKAGE_ROOT/worker/php/detect.py" "$WORKER_ROOT/php/detect.py"
install -d -o "$SERVICE_USER" -g "$SERVICE_GROUP" -m 0755 "$WORKER_ROOT/php/logs"
for name in "${WEB_FILES[@]}"; do
    install -o "$SERVICE_USER" -g "$SERVICE_GROUP" -m 0644 "$PACKAGE_ROOT/web/$name" "$WEB_ROOT/$name"
done
install -d -o "$SERVICE_USER" -g "$SERVICE_GROUP" -m 0755 \
    "$WEB_ROOT/database" "$WEB_ROOT/audio_camera" "$WEB_ROOT/audio_camera/results" "$WEB_ROOT/logs"
if [[ -f "$WEB_ROOT/detect.py" ]]; then mv "$WEB_ROOT/detect.py" "$BACKUP_ROOT/detect.py.webroot-old"; fi

MIGRATION="$(runuser -u "$SERVICE_USER" -- "$PHP_BIN" "$WEB_ROOT/migrate_db.php")"
printf '%s\n' "$MIGRATION"
printf '%s' "$MIGRATION" | "$PY" -c 'import json,sys; r=json.load(sys.stdin); assert r.get("code")=="OK", r'
cd "$WORKER_ROOT"
runuser -u "$SERVICE_USER" -- "$PY" -B - <<'PY'
from vision.reader import GaugeReader
r = GaugeReader(device='cpu')
assert r.version == 'gauge-route1-v3.0.0'
assert r.config['needle']['confidence'] == .5
assert r.mode == 'route1'
r._load_yolo()
r._load_needle()
print(r.version, '配置及模型加载成功（CPU）')
PY

sed -e "s|@SERVICE_USER@|$SERVICE_USER|g" -e "s|@SERVICE_GROUP@|$SERVICE_GROUP|g" \
    -e "s|@WORKER_ROOT@|$WORKER_ROOT|g" "$PACKAGE_ROOT/systemd/firecode-worker.service" \
    > /etc/systemd/system/firecode-worker.service
# Preserve the existing site's URL and polling settings on upgrade.
if [[ ! -f /etc/default/firecode-worker ]]; then
    printf '%s\n' "FIRECODE_SERVER_URL=${FIRECODE_SERVER_URL:-http://127.0.0.1}" \
        "FIRECODE_SERVER_HOST=${FIRECODE_SERVER_HOST:-118.31.169.196}" \
        'FIRECODE_BATCH_SIZE=1' 'FIRECODE_SLEEP_IDLE=30' 'FIRECODE_SLEEP_BUSY=2' \
        > /etc/default/firecode-worker
fi
systemctl daemon-reload
systemctl enable firecode-worker
systemctl start firecode-worker
systemctl status firecode-worker --no-pager -l
echo "部署完成。备份：$BACKUP_ROOT；日志：journalctl -u firecode-worker -f"
