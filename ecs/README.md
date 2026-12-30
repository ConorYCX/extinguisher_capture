# ☁️ Firecode · 压力表识别服务

**v5.1.1 · PHP 8.0+ · SQLite · Python 3.10+ · CPU 推理**

设备上传照片后，PHP 保存原图并加入队列。Worker 定位色区、拟合指针，巡检人员在管理页核对原图与标注。暂停识别期间仍可收图。

[🚀 安装与升级](docs/DEPLOY.md) · [📷 设备协议](docs/DEVICE_CONFIG.md) · [📱 小程序 API](docs/MINI_API.md) · [🧠 模型与权重](docs/MODELS.md) · [🔎 判读规则](docs/WORKFLOW.md)

## 🚀 快速开始

1. 按[部署指南](docs/DEPLOY.md)校验发布包，设置站点目录和主机名。PHP CLI 和站点 PHP-FPM 都需启用 PDO SQLite。
2. 在解压目录执行 `bash scripts/preflight.sh "$WEB_ROOT"`，核对 PHP 路径、扩展、脚本语法和 Python 环境。通过后再执行 `bash scripts/install.sh`，保存脚本输出的备份路径。
3. 打开 `/view_data2.php`，恢复检测。按设备号和上传日期找到一张新照片，检查原图、标注和判定原因。点击设备号查看 IMEI 与 ICCID，点击同一行的上传时间查看上传接口与固件版本。旧记录缺少的信息不会补猜。

> [!TIP]
> 宝塔只安装一个 PHP 版本时自动识别。若安装了多个版本，按站点设置指定路径，例如 `export PHP_BIN=/www/server/php/80/bin/php`。执行 `unset PHP_BIN` 可清除之前设置的错误路径。

## 🔎 巡检流程

```mermaid
flowchart LR
    D[摄像头] --> U[PHP 上传接口]
    U --> Q[(SQLite 待检测队列)]
    Q --> W[Python Worker]
    W --> N[正常]
    W --> R[待复核]
    W --> A[异常待确认]
    R --> H[人工判读]
    A --> H
    H --> N
    H --> F[已确认异常]
```

当前采用 v3 三色和单指针模型，通过亮线与成对边缘拟合针轴。系统判断针段与色区的位置关系，不输出压力数值。

| 在哪里看 | 什么时候进入 | 操作 |
| --- | --- | --- |
| 待复核 | 缺框、指针拟合失败、色区冲突或边界不清 | 对照原图与针轴，选正常或异常 |
| 异常 → 仅待确认 | 模型判定指针在绿区外 | 点“是”确认异常，点“否”转回正常 |

**停止检测**会让当前图片处理完后暂停领取。**开始检测**恢复队列。若系统服务已停，请先按[排障步骤](docs/DEPLOY.md#常见问题)恢复 Worker。

## 🧰 项目结构

| 路径 | 用途 |
| --- | --- |
| [web](web/) | 上传、队列、管理页、复核事务及小程序接口 |
| [worker/php/detect.py](worker/php/detect.py) | 领取图片、调用识别器、提交结果 |
| [worker/vision](worker/vision/) | 全图检测、指针拟合、几何判定和标注图 |
| [worker/weight](worker/weight/) | 当前方案使用的模型和校验清单 |
| [scripts](scripts/) · [systemd](systemd/) · [nginx](nginx/) | 环境预检、安装脚本、服务单元和站点配置示例 |
| [VERSION](VERSION) · [manifest.sha256](manifest.sha256) | 发布版本和文件完整性校验 |

## 🔐 设备与数据

同图同时间重传只入队一次，同秒不同照片分别保存。旧设备仍可上传。可选签名验证服务器回包，HTTP 上传仍为明文。

训练集、旧版权重、服务器密钥和运行数据库均不随包发布。小程序通过业务后端调用 [HTTP API](docs/MINI_API.md)，设备上传及改址继续使用[设备协议](docs/DEVICE_CONFIG.md)。
