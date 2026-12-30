# Firecode 部署包指南

本目录是随服务器一起交付的部署包：固件副本 [audio_camera](audio_camera/)、服务 [ecs](ecs/)（v5.1.1）、结构资料 [assets](assets/)、数据集 [datasets](datasets/) 和发布包 [releases](releases/)。先读 [readme.md](readme.md)；服务细节见 [ecs/AGENT.md](ecs/AGENT.md)，固件细节见 [audio_camera/AGENT.md](audio_camera/AGENT.md)。

## 目录用途

| 目录 | 内容 | 说明 |
| --- | --- | --- |
| [audio_camera](audio_camera/) | 固件 v5.0 源码副本 | 供编译、烧录和核对，不含本机配置 |
| [ecs](ecs/) | 识别与复核服务 v5.1.1 | 可独立部署，改动后需重新打包 |
| [assets](assets/) | 盒体、盖板、开发板模型与结构资料 | 服务和文档引用 |
| [datasets](datasets/) | route1 数据集副本 | 图片一份、三套标签、labelme JSON、weights/ |
| [releases](releases/) | 已发布的服务压缩包与校验值 | 随仓库提交，v5.1.1 |

## 服务与发布

- 版本见 [ecs/VERSION](ecs/VERSION)（`gauge-route1-v5.1.1`）。发布清单 [ecs/manifest.sha256](ecs/manifest.sha256) 覆盖 `ecs/` 下除自身外的全部 44 个文件，含 `AGENT.md`；改动其中任何文件后清单即失效。
- 重新打包运行 `.\ecs\build_release.ps1`，它调用 `ecs/scripts/build_release.py`：重写 `manifest.sha256`，在 `releases/` 生成 `firecode-ecs-<版本>.tar.gz` 与同名 `.sha256`（同名文件会被覆盖），并把结果写入 `outputs/verification/release.json`。脚本要求 `ecs/` 内没有 `web/database`、`web/logs`、`web/audio_camera`、`.env`、`.db` 和 `.log`。`releases/` 已纳入版本控制，打包结果需与代码一起提交。
- 上传服务器后先执行 `sha256sum -c firecode-ecs-gauge-route1-v5.1.1.tar.gz.sha256`，再按 [安装与升级](ecs/docs/DEPLOY.md) 核对站点备份和数据库快照，保留回滚版本。
- 本包的 `ecs/` 不含 `tests/` 与 `tools/`，回归测试和发布校验在开发仓库 `firecode/检测/new_train` 中运行。
- 不要把数据库、站点密钥、设备标识、用户照片和运行日志打进发布包。

## 固件副本

`audio_camera/` 与本地包 `firecode/audio_camera` 的源码逐文件一致，缺少的只是本机专用文件：`main/device_local.h`、`.vscode`、`.clangd`、`CODE_REVIEW.md`、`sdkconfig.old`、`managed_components`，以及空的 `main/inc` 和 `components/components/usb/iot_usbh_modem/src`。构建前先由 `main/device_local.example.h` 复制出 `main/device_local.h`，填写设备号、上传地址和授时主机，命令见 [audio_camera/AGENT.md](audio_camera/AGENT.md)。两处都要改时先确定以哪一处为准，再同步另一处。

## 数据集

[datasets](datasets/) 是 `firecode/检测/new_train/datasets/route1` 的副本，原目录未改动：图片只在 `images/` 存一份，`colors/`、`four_class/`、`needle/` 各含 `labels/` 与 `data.yaml`，`labelme/` 只放 JSON，`weights/` 存放未在服务器使用的权重。`manifest.json` 与 `split.csv` 的 `path` 字段指向 `datasets/images/…`，`source` 保留源项目的溯源路径。布局和训练前的准备见 [README](datasets/README.md)。`images/train/` 有 4,101 个文件，超过 GitHub 建议的单目录 3,000 个条目，克隆和网页浏览会变慢。

## 仓库边界

- 本目录是 Git 仓库。`.gitignore` 已忽略 `/audio_camera/main/device_local.h`、`/ecs/web/database/`、`/ecs/web/logs/`、`/ecs/web/audio_camera/`、`/ecs/worker/php/logs/`、`/outputs/`、`__pycache__/`、`*.pyc`、`*.env`。
- `datasets/`、`assets/`、`releases/` 已随仓库提交。`datasets/` 含 4,426 张真实压力表照片，仓库公开可见；新增照片前先确认可以公开。
- 不得提交 `device_local.h`、固件产物、站点密钥、运行数据库和真实设备日志。全部历史提交已核查，没有明文凭据；一旦凭据进入提交，先更换密钥再清理历史。
