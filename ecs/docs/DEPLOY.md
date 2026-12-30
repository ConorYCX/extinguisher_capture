[← 项目首页](../README.md)

# 安装、升级与回退

适用于使用 systemd 的 Linux 站点。当前站点使用宝塔 PHP 8.0.26 和 Python 3.11.6。请先核对站点根目录、PHP 路径、运行用户和虚拟主机名。安装需要 root 权限，识别进程默认以 `www` 身份运行。

## 升级前核对上传入口

发布包只提供 `audio_camera2.php` 作为照片上传入口。安装脚本保留站点已有的 `audio_camera1.php`。两个地址共用新版代码时，服务端按入口脚本文件名记录来源。独立运行旧代码的入口不会自动新增上报记录字段。完整安装会为主库、正常库和异常库增加两个可空字段。

升级后点击管理页的上传时间查看接口和版本。旧设备无需更新即可继续上传。要显示固件版本，设备须烧录支持上报的构建，即使之前的构建也叫 v5.0。

## 准备发布包

已有 `.tar.gz` 和配套的 `.sha256` 时，可直接跳到下一节。需要从本地源码打包时，在包含 `ecs` 目录的项目根目录执行。第二条独立验证命令仅适用于含测试数据的 `new_train` 工作区。

```powershell
& .\ecs\build_release.ps1
& .\.venv-yolo\Scripts\python.exe -B tests\verify_release.py
```

从 `releases/` 取出同名的两个文件，上传至服务器 `/root`。旧发布包和数据库备份请保留在站点目录之外。

## 站点准备

- 安装 Python 3.10+、venv、PHP 8.0+ 和 PDO SQLite。确认 PHP CLI 与网站的 PHP-FPM 均启用 SQLite。首次安装需要能下载 Python 依赖。
- 合并 [Nginx 示例](../nginx/firecode-security.conf.example)，核对 `client_max_body_size 16m` 和 PHP `post_max_size`、`upload_max_filesize`。运行 `nginx -t` 通过后再重载。
- 禁止从公网读取数据库、日志和配置。管理页及照片仅供授权人员访问。领取、写回和 Worker 控制入口限本机访问，设备上传及回执入口须保留。示例配置只覆盖部分路径，安装脚本不会替你修改 Nginx。
- 升级前暂停识别，保存当前服务文件和数据库快照。涉及跨库复核时，选择没有人工写入的维护时段。

## 安装

请将示例中的 `camera.example.com` 和站点根目录替换成实际值。已有 `/etc/default/firecode-worker` 时安装程序保留现有设置，核对 Host 是否匹配。可选回包认证需要配置 PHP-FPM，详见[设备协议](DEVICE_CONFIG.md)。

在同一个 root 终端依次执行。版本号应与收到的文件名一致。先确认校验和、站点路径和预检输出。

```bash
set -e
cd /root
pkg=firecode-ecs-gauge-route1-v5.1.1.tar.gz
sha256sum -c "$pkg.sha256"
stage=$(mktemp -d /root/firecode-route1.XXXXXX)
tar -xzf "$pkg" -C "$stage"
cd "$stage"
sha256sum -c manifest.sha256
export WEB_ROOT=/www/wwwroot/camera.example.com
export WORKER_ROOT=/opt/firecode-worker
export SERVICE_USER=www
unset PHP_BIN  # 自动选择唯一的宝塔版本，未安装宝塔 PHP 时使用 PATH 中的 php
# 多版本共存时取消下一行注释，填写与站点相同的版本
# export PHP_BIN=/www/server/php/80/bin/php
export PYTHON_BIN=python3
export FIRECODE_SERVER_URL=http://127.0.0.1
export FIRECODE_SERVER_HOST=camera.example.com
bash scripts/preflight.sh "$WEB_ROOT"
```

确认预检通过后执行安装。脚本会停止旧服务，将原程序、权重、服务配置及 SQLite 快照备份到 `/root/firecode-backup.XXXXXX`，再安装依赖、复制站点文件、迁移数据库、加载模型并启动服务。记下日志中的实际备份路径。

```bash
bash scripts/install.sh
systemctl status firecode-worker --no-pager -l
journalctl -u firecode-worker -n 50 --no-pager
curl -fsS -H "Host: $FIRECODE_SERVER_HOST" "$FIRECODE_SERVER_URL/view_data2.php?action=control_status"
```

首次安装会写入 `/etc/default/firecode-worker`。升级保留已有配置。修改后执行 `systemctl restart firecode-worker`。在管理页恢复检测，确认新上传的照片离开队列、标注图可打开。已有归档不会重新推理。

## 常见问题

| 现象 | 检查方法 |
| --- | --- |
| 回环请求返回 404 | 检查 `FIRECODE_SERVER_URL` 和 `FIRECODE_SERVER_HOST`。前者用于连接，后者选择本站虚拟主机 |
| 点击开始后队列不动 | 检查 systemd 状态、Worker 日志及队列开关，再核对领取和提交接口的访问权限 |
| 模型校验失败 | 核对 [模型清单](../worker/weight/manifest.json) 和 [选择配置](../worker/vision/configs/selection.json)，恢复同一版本的完整包 |
| 标注图缺失或写库失败 | 核对 PHP 与 Worker 用户能否访问所需目录，检查 `database`、`logs` 和 `audio_camera/results` 的写入权限 |
| 小程序返回 503 | 检查 PHP-FPM 是否读取了 [API 密钥](MINI_API.md)，重载对应 PHP 进程 |

## 回退

1. 暂停检测并执行 `systemctl stop firecode-worker`。先备份当前状态，避免丢失升级后的新上传和人工结论。
2. 从同一次安装备份中恢复 `vision/`、`weight/`、`php/detect.py`、站点 PHP、环境文件和 systemd 单元。移出仅新版本使用的入口。按备份中的 `python-requirements.txt` 核对依赖。
3. 兼容的新增数据库列可保留。若确需恢复快照，先核对三个库的新增记录和对应图片，避免直接覆盖。
4. 执行 `systemctl daemon-reload` 和 `systemctl start firecode-worker`，按安装后的方法验证一张新照片。
