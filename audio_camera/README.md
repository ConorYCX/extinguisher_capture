# 📷 Firecode · 压力表相机

**v5.0 · ESP32-S3 · ESP-IDF 4.4.7 · 4G / Wi-Fi**

定时或由 GPIO18 低电平唤醒，联网授时后拍摄压力表。设备自动调整补光，选出一张 JPEG 上传，收到服务器回执后断电深睡。

[快速开始](#快速开始) · [串口自检](#串口自检) · [配置模板](main/device_local.example.h) · [故障排查](tests/modem_host/README.md)

固件版本由 [version.txt](version.txt) 唯一指定。仅在准备推送新版本时修改，日常构建、测试和烧录保持不变。串口启动日志中的 `App version` 显示发布版本，ELF 摘要区分同版本的不同构建。拍照上传时，固件从应用描述中读取此版本，随表单字段 `firmware_version` 发送。更新 ECS 后，在管理页点击上传时间查看接口与版本。早期构建未发送版本号，显示为“未上报”。

## 快速开始

Windows 下使用 PowerShell。先核对 [编译脚本](build_upload.ps1) 与 [烧录脚本](flash_firmware.ps1) 的 ESP-IDF 工具链路径。离线测试还需要 MSVC，串口工具需要 pyserial。

```powershell
if (!(Test-Path main/device_local.h)) {
    Copy-Item main/device_local.example.h main/device_local.h
}
```

编辑 `main/device_local.h`，再运行下方命令。该文件由 Git 忽略，请勿提交真实凭据、固件或串口日志。

| 配置 | 填写方法 |
| --- | --- |
| `CAMERA_UPLOAD_CLIENT_ID` | 1–64 位字母、数字、下划线或连字符。留空先用 IMEI，再用 MAC |
| `CAMERA_DEFAULT_SERVER` | 完整上传地址，如 `http://camera.example.com/audio_camera2.php` |
| `CAMERA_TIME_HOST` | 授时主机名或 IPv4。menuconfig 非空主授时地址优先 |
| `CAMERA_WIFI_ENABLE` | 默认 0，仅用 4G。设为 1 时填写 SSID 和密码，Wi-Fi 失败后转 4G |
| `CAMERA_REPLY_KEY` | 留空兼容旧站点。启用方法见下方 |

```powershell
.\check_4g.cmd --test
.\build_upload.ps1
```

> [!IMPORTANT]
> **完整烧录会恢复编译时的设备号和服务器地址，并在重启后拍照上传。** 确认目标板、配置及串口，再执行 `.\flash_firmware.ps1 -Port COM3`。下文的 COM3 只是示例。

## 串口自检

双击 `check_4g.cmd` 可打开菜单。也可在项目根目录直接运行下列命令。

| 想检查什么 | 命令 | 通过标志 |
| --- | --- | --- |
| 📡 入网、授时和上传端口 | `.\check_4g.cmd --port COM3 --repair` | `CELLULAR_CHECK_PASS` |
| 📸 取回本地照片 | `.\check_4g.cmd --port COM3 --photo` | 在 `build/` 生成完整 JPEG |
| 👀 监听下次自然唤醒 | `.\check_4g.cmd --port COM3 --seconds 1200` | 收图回执和休眠日志 |
| ☁️ 复位并真实上传 | `.\check_4g.cmd --port COM3 --reset` | `UPLOAD_CONFIRMED` 后出现 `Deep sleep for` |

维护命令会复位设备。冷启动握手窗口为 3 秒，旧固件或握手失败可能进入正常上传。端口连通不能证明服务器已经收图。日志提示固件不匹配时，先核对板上 ELF 摘要与本地构建。

## 🔧 代码导航

| 目录 | 主要职责 |
| --- | --- |
| [main.c](main/main.c) · [demo.c](main/demo.c) | 供电、唤醒、拍照、上传和休眠 |
| [imaging](main/imaging/) | 取帧、曝光、补光和表盘评分 |
| [network](main/network/) | ML307、EC800E、Wi-Fi、授时与 HTTP 重传 |
| [protocol](main/protocol/) | 收图确认、回包认证、远程配置与回执 |
| [components](components/) · [tests](tests/modem_host/) | 驱动与依赖、模拟串口和离线回归 |

## 🔐 运行边界

- 取帧共用 20 秒预算。弱网恢复按启动后 360 秒软预算限制，420 秒独立定时器兜底。超时复位后先休眠 30 分钟。GPIO18 持续低电平会反复唤醒。
- 先在 PHP-FPM 设置 `FIRECODE_REPLY_KEY`，再将同一 64 位小写十六进制字符串配置到设备。改址前须配置新旧两个站点。验签失败时拒绝回包，日志显示 `REPLY_AUTH_FAILED`。HMAC 仅验证回包，HTTP 图像未加密。
- 设备号和地址保存在 NVS，正常唤醒沿用。遇到 NVS 错误先备份，避免直接擦除设备身份。
