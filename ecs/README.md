# ECS 安装与升级

当前识别版本：`stream-gauge-needle-v1.0.1`。适用于现有宝塔 PHP 8.2 + SQLite、Python 3.10 及以上、systemd 环境。无显卡可使用 CPU。

## 文件与服务器目录

| 包内文件 | 安装位置或作用 |
|---|---|
| `web/audio_camera2.php` | 站点根目录：接收设备图片并写入待处理队列 |
| `web/get_pending_images.php` | 站点根目录：领取任务与租约 |
| `web/classify_batch.php` | 站点根目录：回写识别、原因与标注图 |
| `web/recognition_details.php` | 站点根目录：结果诊断、图片保存与页面辅助函数，必须一起上传 |
| `web/migrate_db.php` | 站点根目录：创建或补充数据库表、列与索引，可重复运行 |
| `web/view_data2.php` | 站点根目录：原图、结果图、状态、详情和人工复核页面 |
| `worker/php/detect.py` | `/opt/firecode-worker/php/detect.py`，常驻领取、识别、提交 |
| `worker/vision/` | `/opt/firecode-worker/vision/`，完整识别模块 |
| `worker/vision/models/` | `best.pt` 为表盘，`needle_best.pt` 为指针；附指针模型来源说明 |
| `worker/vision/configs/` | YOLO/拟合配置及独立 blue、white HSV 文件 |
| `systemd/firecode-worker.service` | 安装时替换占位符后写入 `/etc/systemd/system/` |
| `scripts/preflight.sh` / `install.sh` | 环境检查；备份、依赖、安装、迁移和服务启动 |
| `nginx/firecode-security.conf.example` | 站点 Nginx 配置参考，由宝塔中手动合并 |
| `manifest.sha256` / `VERSION` | 包内完整性清单与版本 |
| `build_release.ps1` | Windows 本地重新生成清单和压缩包 |

默认站点根目录为 `/www/wwwroot/118.31.169.196`，服务账号 `www`，PHP 为 `/www/server/php/82/bin/php`，Python 虚拟环境为 `/opt/firecode-worker/.venv`。

## 上传并解压

用宝塔文件面板把 `deploy2/firecode-ecs-gauge-needle-v1.0.1.tar.gz` 和同名 `.sha256` 上传到服务器 `/root/`。随后在宝塔终端以 root 执行：

```bash
cd /root
sha256sum -c firecode-ecs-gauge-needle-v1.0.1.tar.gz.sha256
# 每次解压到新的目录，避免混入以前的发布文件
FIRECODE_PACKAGE_DIR=$(mktemp -d /root/firecode-ecs2.XXXXXX)
tar -xzf /root/firecode-ecs-gauge-needle-v1.0.1.tar.gz -C "$FIRECODE_PACKAGE_DIR"
cd "$FIRECODE_PACKAGE_DIR"
bash -n scripts/preflight.sh scripts/install.sh
sha256sum -c manifest.sha256
bash scripts/preflight.sh /www/wwwroot/118.31.169.196
```

压缩包顶层直接是 `web/`、`worker/`、`scripts/` 等；解压后无需再进入一层 `ecs/`。若使用文件夹上传，也要上传整个 `ecs` 内容，包含 `manifest.sha256`。

若 Python 虚拟环境模块缺失，Ubuntu/Debian 使用与 Python 对应的 venv 包，例如：

```bash
apt update
apt install -y python3.10-venv
```

在宝塔对应 PHP 版本中启用 `pdo_sqlite`。安装前检查会验证这一项。

## 安装

仍在刚解压的目录执行：

```bash
WEB_ROOT=/www/wwwroot/118.31.169.196 \
WORKER_ROOT=/opt/firecode-worker \
SERVICE_USER=www \
PHP_BIN=/www/server/php/82/bin/php \
PYTHON_BIN=python3 \
FIRECODE_SERVER_URL=http://127.0.0.1 \
bash scripts/install.sh
```

脚本先检查清单、PHP 语法和环境，再停止现有 Worker。已有 PHP、vision、Worker 入口、服务配置及三套 SQLite 的在线快照会备份至终端显示的 `/root/firecode-backup.XXXXXX`。

随后脚本安装 Python 依赖，使用 Ultralytics 8.4.194；如没有可用 PyTorch，则安装 CPU 版本。Ultralytics 安装结束后统一使用 `opencv-python-headless`，避免服务器缺少 `libGL.so.1`。完整复制 vision（含模型及配置），更新全部六个 PHP，执行数据库迁移，以 `www` 身份验证模型加载，然后安装并启动 systemd 服务。

原上传图片保留，迁移只补充表结构。已有 `/etc/default/firecode-worker` 会保留，新安装才创建默认环境配置。**升级时命令中的 `FIRECODE_SERVER_URL` 不覆盖原环境文件**；如需修改，编辑该文件后重启服务。

Nginx 站点配置需允许 `client_max_body_size 16m;`，对应 PHP 的 `post_max_size` 至少为 `16M`，以接收标注图回写。将 `nginx/firecode-security.conf.example` 的相关内容合并到宝塔对应站点，保留现有 PHP 配置，然后测试并重载：

```bash
/www/server/nginx/sbin/nginx -t
/www/server/nginx/sbin/nginx -s reload
```

PHP 配置更改后在宝塔重启 PHP 8.2。安装脚本不自动改写 Nginx/PHP 配置。

## 验证

```bash
systemctl status firecode-worker --no-pager -l
journalctl -u firecode-worker -n 100 --no-pager
curl -I http://127.0.0.1/view_data2.php

cd /opt/firecode-worker
runuser -u www -- /opt/firecode-worker/.venv/bin/python -B - <<'PY'
from vision.reader import GaugeReader
from ultralytics import YOLO
r = GaugeReader(device='cpu')
print('版本:', r.version)
print('指针门槛:', r.config['needle']['fit']['confidence'])
print('指针输入:', r.needle_input_scope)
print('不确定底色优先:', r.config['dial_background']['unknown_preferred_family'])
r._load_yolo()
YOLO(str(r.needle_weights))
print('配置及模型加载成功（CPU）')
PY
```

应显示 v1.0.1、0.7、`full_image`、`white`。这只验证加载；再通过设备上传一张新图片，在 `view_data2.php` 中确认结果图、角度和原因。

流程是上传入队 → Worker 领取 → 下载原图 → YOLO 表盘 → ROI 内底色与全部 HSV 规则 → YOLO 指针与 ROI 内边缘拟合 → 正常/异常/复核 → 保存结果图并回写。默认空闲轮询间隔 30 秒。底色明确时对应规则优先，不明确时 white 优先；所有规则仍会运行。指针在可靠绿区内为正常，在外为异常，边缘或证据不足为复核。

旧记录不会自动重新识别；旧记录缺少结果图时显示“未生成／旧记录”。Web 页面已去掉 ID 与可自动判读显示；正常详情三行，异常/复核加原因一行，两张缩略图高度一致。

若本机 URL 没进入该站点，在 `/etc/default/firecode-worker` 将 `FIRECODE_SERVER_URL` 改为能访问该站点的地址（如 `http://118.31.169.196`），然后重启 Worker。也可在 Nginx 中配置本机访问路由。账号目录权限以 `www` 可读模型、可写 SQLite/上传目录为准。

## 运维与回退

```bash
# 配置或模型更新后重启
systemctl restart firecode-worker
# 连续查看日志
journalctl -u firecode-worker -f
# 停止自动识别（上传仍可入队）
systemctl stop firecode-worker
```

安装中断时终端会显示备份路径；修复依赖或环境后可在同一发布目录重新执行安装脚本。重试会另建备份，首次升级前的备份请保留。

如需恢复升级前代码，先确认原备份目录包含 `vision/` 和 Worker 入口，再替换下面示例路径：

```bash
systemctl stop firecode-worker
FIRECODE_BACKUP=/root/firecode-backup.这里改成实际后缀
test -d "$FIRECODE_BACKUP/vision" && test -f "$FIRECODE_BACKUP/detect.py" || exit 1
# 把当前代码留作故障排查，避免直接删除
FIRECODE_FAILED=$(mktemp -d /root/firecode-failed.XXXXXX)
mv /opt/firecode-worker/vision "$FIRECODE_FAILED/vision"
cp -a "$FIRECODE_BACKUP/vision" /opt/firecode-worker/vision
cp -a "$FIRECODE_BACKUP/detect.py" /opt/firecode-worker/php/detect.py
cp -a "$FIRECODE_BACKUP/web/." /www/wwwroot/118.31.169.196/
if [ -f "$FIRECODE_BACKUP/firecode-worker.service" ]; then
  cp -a "$FIRECODE_BACKUP/firecode-worker.service" /etc/systemd/system/firecode-worker.service
fi
if [ -f "$FIRECODE_BACKUP/firecode-worker" ]; then
  cp -a "$FIRECODE_BACKUP/firecode-worker" /etc/default/firecode-worker
fi
systemctl daemon-reload
systemctl start firecode-worker
journalctl -u firecode-worker -n 80 --no-pager
```

依赖升级不会整体备份虚拟环境；若旧代码需要旧依赖，参考备份中的 `python-requirements.txt` 恢复对应依赖后再启动。数据库迁移为增列，代码回退时通常保留现库；不要直接用旧快照覆盖产生新上传数据的现库。

本发布包不包含服务器运行时数据库、设备上传原图、虚拟环境、训练数据及训练过程文件。
