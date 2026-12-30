# Firecode ECS 开发指南

这里是可独立部署的服务源码。当前 v5.1.1。读 [README](README.md) 了解部署结构，读 [安装与升级](docs/DEPLOY.md) 核对目标环境。修改本地 ecs 目录不会自动发布到服务器。

## 一张照片的处理路径

1. [上传接口](web/audio_camera2.php) 保存图片，写 SQLite 主库并返回设备配置。站点自行维护 `audio_camera1.php`，打包和安装时均排除该文件。服务端记录入口名，旧固件可缺少 IMEI、ICCID、固件版本和配置协议号。归档与人工转库均需保留上传接口和固件版本。保留成功响应中历史字段 `imei` 表示客户端设备号的兼容语义，真实硬件标识按字符串处理。新设备的 `config_protocol=1`、[配置存储](web/control_store.php) 和 [设备回执](web/device_config_ack.php) 要联测，详见 [设备协议](docs/DEVICE_CONFIG.md)。
2. [Worker](worker/php/detect.py) 从 [任务队列](web/get_pending_images.php) 按租约领取原图，经识别器生成结论与标注图，交 [批量回写](web/classify_batch.php)。保持暂停时仍能上传。修改领取、超时或重试逻辑时检查重复回写和过期租约。
3. [管理页](web/view_data2.php) 与 [小程序入口](web/mini_v1.php) 共用 [复核逻辑](web/review_store.php)。上传日期按 `upload_time` 当地日筛选，取当日零点至次日零点的左闭右开区间，可与设备号同时使用。保留顶部筛选栏吸顶、设备标识折叠展示。小程序凭证只由可信后端持有，见 [API](docs/MINI_API.md)。

| 机器结论 | 存放 | 人工操作 |
| --- | --- | --- |
| `normal` | `audio_camera_normal.db` | 自动归档 |
| `abnormal` | `audio_camera_abnormal.db`，待确认 | 确认后留库，否决转正常库 |
| `review` | `audio_camera.db`，`status=2` | 选择正常或异常后直接归档 |

保留机器结论 `machine_classification`、人工结论 `human_decision` 和 UTC 时间 `reviewed_at`。跨库调整沿用 ATTACH 与事务，保留原始记录关联及图片哈希。目标冲突须回滚，已处理的重复请求返回 409。不要直接手改记录代替复核。

## 识别器与版本

- 入口为 [paired.py](worker/vision/paired.py) 的 `make_reader`。本地第一路线也调用这里。默认从 [selection.json](worker/vision/configs/selection.json) 读取三色 `v3_colors.pt` 和单指针 `v3_needle.pt`，二者均检测全图。顺序重试和阈值见 [判读规则](docs/WORKFLOW.md)。
- [dual.py](worker/vision/dual.py) 在指针区域独立拟合亮线和成对边缘，针轴相差 180° 视为同轴。由 [geometry.py](worker/vision/geometry.py) 比较有限针段与绿区。检查反光、印字、针框偏移和结果冲突。框置信度不能证明针轴正确，证据不足应保留复核。
- 修改权重时同时核对类别映射、[权重清单](worker/weight/manifest.json)、选择配置、[几何参数](worker/vision/configs/workflow.yaml) 和对应哈希。按 [模型说明](docs/MODELS.md) 记录基线与新版本。服务包只带实际使用的权重。

## 验证和发布

开发仓库中从上一级 `new_train` 运行，使用项目 Python。单独拿到服务包时按 [部署文档](docs/DEPLOY.md) 做预检。

- 基础回归用 `python -B -m unittest discover -s tests`。接口修改在临时数据库跑 `tests/verify_interfaces.py`、`tests/verify_mini.py`。页面变动再跑 `tests/verify_sticky.py`。用 `--help` 确认 PHP 和浏览器路径。
- 识别修改用 `tests/dual_replay.py` 对齐同一份样本和哈希。统计漏针、错判正常、异常待确认、待复核，查看角差较大的原图。复核率降低不能替代准确性验证。
- 发布时更新版本和文档，运行 `python -B tools/build_release.py` 再用 `python -B tests/verify_release.py` 验证独立包。保留回滚版本。生产操作前核对备份、数据库、图片和服务路径。不要将数据库、真实密钥、设备标识、用户照片或运行日志打进发布包。
