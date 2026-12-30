# 🧯 Firecode · 灭火器压力表巡检

ESP32-S3 相机定时拍照，通过 4G 或 Wi-Fi 上传。服务器定位色区和指针，保留原图、标注图与判定依据，供巡检人员确认。

[📷 设备固件](audio_camera/README.md) · [☁️ 服务部署](ecs/docs/DEPLOY.md) · [🔌 设备协议](ecs/docs/DEVICE_CONFIG.md) · [📱 小程序接口](ecs/docs/MINI_API.md)

## 系统组成

| 目录 | 用途 |
| --- | --- |
| [audio_camera](audio_camera/) | 固件 **v5.0**，负责唤醒、授时、补光、拍照、上传与深睡 |
| [ecs](ecs/) | 服务 **v5.1.1**，包含 PHP 接口、SQLite、Python Worker、模型和管理页 |
| [assets](assets/) | 盒体、盖板、开发板模型与结构资料 |

固件与服务独立发布。固件版本由 [version.txt](audio_camera/version.txt) 指定。服务版本见 [VERSION](ecs/VERSION)。

## 🚀 首次运行

1. **部署服务**　按[安装指南](ecs/docs/DEPLOY.md)设置站点根目录和实际主机名，完成预检、备份和安装。确认 Worker 正常运行。
2. **配置设备**　复制 [配置模板](audio_camera/main/device_local.example.h) 为同目录的 `device_local.h`，填写设备号、上传 URL 和授时主机。按[固件说明](audio_camera/README.md)编译并烧录。
3. **验证链路**　在串口日志中确认 `UPLOAD_CONFIRMED`，再到 `view_data2.php` 按设备号和日期查询原图及判定。服务异步识别，上传成功时结果可能还在排队。

> [!TIP]
> 只检查设备时，在 `audio_camera` 下双击 `check_4g.cmd`。选择 **4** 做离线测试，**5** 测试网络，**6** 取回本地照片。主动自检会复位设备，旧固件或握手失败时可能触发正常上传。

## 🔎 查看结果

| 状态 | 处理方式 |
| --- | --- |
| 正常 | 自动归档 |
| 异常待确认 | 对照原图确认。选“是”保留异常，选“否”转入正常库 |
| 待复核 | 证据不足或存在冲突，由人工选择正常或异常 |

系统判断针段与色区的相对位置，不输出压力数值。判定依据见[识别流程](ecs/docs/WORKFLOW.md)。
