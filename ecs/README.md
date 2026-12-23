# ECS发布与部署

识别模型版本为 `gauge-route1-v3.0.0`，本次服务器修正包版本为 `gauge-route1-v3.0.1`，默认第一路线、CPU。包含9个PHP、Worker、vision、统一weight目录、systemd和安装脚本。训练集和本地测试工具不上传。

## 本地打包

在项目根目录PowerShell执行：

```powershell
& '.\检测\new_train\ecs\build_release.ps1'
```

生成 `检测/new_train/releases/firecode-ecs-gauge-route1-v3.0.1.tar.gz`及 `.sha256`。宝塔将这两个文件上传服务器 `/root`。也可将本目录完整上传临时目录，运行下面的安装脚本。

## 宝塔终端／SSH安装

以下示例站点为 `/www/wwwroot/118.31.169.196`、PHP8.2、Worker为 `/opt/firecode-worker`。如实际路径不同，先改对应变量。Python需要3.10或更高，并具备venv。

```bash
cd /root
sha256sum -c firecode-ecs-gauge-route1-v3.0.1.tar.gz.sha256
FIRECODE_STAGE=$(mktemp -d /root/firecode-route1.XXXXXX)
tar -xzf firecode-ecs-gauge-route1-v3.0.1.tar.gz -C "$FIRECODE_STAGE"
cd "$FIRECODE_STAGE"
bash -n scripts/install.sh
bash -n scripts/preflight.sh
sha256sum -c manifest.sha256
PHP_BIN=/www/server/php/82/bin/php bash scripts/preflight.sh /www/wwwroot/118.31.169.196
WEB_ROOT=/www/wwwroot/118.31.169.196 \
WORKER_ROOT=/opt/firecode-worker SERVICE_USER=www \
PHP_BIN=/www/server/php/82/bin/php PYTHON_BIN=python3 \
FIRECODE_SERVER_URL=http://127.0.0.1 bash scripts/install.sh
systemctl status firecode-worker --no-pager -l
journalctl -u firecode-worker -n 100 --no-pager
```

压缩包顶层直接是web、worker、scripts等目录。安装脚本自动备份原PHP、vision、weight、Worker脚本、服务配置和SQLite快照到 `/root/firecode-backup.XXXXXX`，随后复制9个PHP、替换Worker代码和权重、迁移数据库、安装依赖、启动服务。安装日志会打印实际备份路径。

如本轮仅在宝塔上传了文件，也应运行包内 `scripts/install.sh`；不能只替换vision，因为现在还需要同级weight、新Worker脚本和PHP控制接口。

## 配置与核验

升级会保留已有 `/etc/default/firecode-worker`。确认该文件的 `FIRECODE_SERVER_URL` 能从本机访问同一个站点，例如 `http://127.0.0.1`；修改后执行：

```bash
cat /etc/default/firecode-worker
curl -fsS 'http://127.0.0.1/view_data2.php?action=control_status'
cd /opt/firecode-worker
runuser -u www -- .venv/bin/python -B - <<'PY'
from vision.reader import GaugeReader
r=GaugeReader(device='cpu')
r._load_yolo(); r._load_needle()
print('版本:',r.version,'路线:',r.mode,'指针门槛:',r.config['needle']['confidence'])
print('色区:',r.weights,'指针:',r.needle_weights)
PY
systemctl restart firecode-worker
journalctl -u firecode-worker -f
```

若127.0.0.1返回Nginx 404，先执行 `curl -i -H 'Host: 118.31.169.196' http://127.0.0.1/worker_control.php`。返回code=OK则表示需要Host才能选中宝塔站点。在 `/etc/default/firecode-worker` 中设置两行：

```ini
FIRECODE_SERVER_URL=http://127.0.0.1
FIRECODE_SERVER_HOST=118.31.169.196
```

重启Worker使其生效。URL决定本机回环连接，Host决定选择哪个虚拟站点，保留控制接口的回环限制。此功能要求使用当前修订的php/detect.py，旧已上传包需同步更新该文件。数据库迁移可重复执行：

```bash
runuser -u www -- /www/server/php/82/bin/php /www/wwwroot/118.31.169.196/migrate_db.php
```

网页打开 `/view_data2.php`：顶部开始／停止控制队列，当前正在识别的一张会完成后暂停；开始按钮恢复队列，要求systemd服务本身在运行。原图和结果图同高，异常或复核附简要原因。旧记录不会自动重新检测。

9个PHP为 `audio_camera2.php`、`get_pending_images.php`、`recognition_details.php`、`classify_batch.php`、`migrate_db.php`、`view_data2.php`、`control_store.php`、`worker_control.php`、`device_config_ack.php`。

Nginx设置 `client_max_body_size 16m;`，PHP `post_max_size`至少16M，启用PDO SQLite；合并 `nginx/firecode-security.conf.example` 到站点配置并先检查再重载。`www`需要读取vision和weight、写入database、logs和audio_camera/results。依赖使用headless OpenCV避免libGL.so.1错误，不依赖CUDA。

## 设备改址与回退

设备改址需要同时升级 `firecode/audio_camera` 固件，新代码已编译，尚需实机验证。填写待发配置后服务器保存，原ID上传时下发，设备NVS保存并回执后弹窗自动清除。发送前可删除取消；已下发无法撤回。地址当前支持HTTP80，与原生4G传输一致。详见 `DEVICE_CONFIG.md`。

回退前停止服务，按安装日志的备份路径恢复原vision、weight、php/detect.py、web文件及服务配置，必要时恢复相容Python依赖，再启动服务。数据库已增列可保留，避免用旧快照覆盖后续上传。新增加而旧版本不存在的PHP应随回退移出站点。

本轮修改前的本地备份位于 `../backups/ecs_before_controls_20261208_135118.zip`。识别实现详见 `WORKFLOW.md`。
