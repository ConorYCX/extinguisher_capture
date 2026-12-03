#!/usr/bin/env bash
set -euo pipefail
WEB_ROOT="${1:-/www/wwwroot/118.31.169.196}"
WORKER_ROOT="${WORKER_ROOT:-/opt/firecode-worker}"
if [[ -x /www/server/php/82/bin/php ]]; then PHP_BIN="${PHP_BIN:-/www/server/php/82/bin/php}"; else PHP_BIN="${PHP_BIN:-php}"; fi
PYTHON_BIN="${PYTHON_BIN:-python3}"
printf 'Web: %s\nWorker: %s\nPHP: %s\n' "$WEB_ROOT" "$WORKER_ROOT" "$PHP_BIN"
test -d "$WEB_ROOT"
"$PHP_BIN" -r 'echo "PHP ",PHP_VERSION,"\n";'
"$PHP_BIN" -r 'if (!in_array("sqlite", PDO::getAvailableDrivers(), true)) {fwrite(STDERR,"缺少pdo_sqlite\n"); exit(1);} echo "pdo_sqlite OK\n";'
"$PYTHON_BIN" -c 'import sys,sqlite3; assert sys.version_info >= (3,10); print(sys.version)'
id "${SERVICE_USER:-www}"
for path in "$WEB_ROOT/database" "$WEB_ROOT/audio_camera"; do
    if [[ -d "$path" ]]; then stat -c '%U:%G %a %n' "$path"; else echo "安装时创建：$path"; fi
done
if [[ -x "$WORKER_ROOT/.venv/bin/python" ]]; then
    "$WORKER_ROOT/.venv/bin/python" -c 'import torch, cv2, ultralytics; print("torch",torch.__version__,"CUDA",torch.cuda.is_available(),"cv2",cv2.__version__,"ultralytics",ultralytics.__version__)' \
        || echo '现有 Python 依赖检查未通过；安装脚本将安装依赖并统一 headless OpenCV。'
fi
systemctl status firecode-worker --no-pager -l 2>/dev/null || true
curl -sS -o /dev/null -w '本机管理页 HTTP %{http_code}\n' --max-time 5 http://127.0.0.1/view_data2.php || true
