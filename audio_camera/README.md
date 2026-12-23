# 摄像头固件（ESP32-S3）

设备拍照上传服务器，当前仅使用4G，支持网络授时、自适应曝光补光、休眠，以及服务器远程修改client_id和上传地址。

## Wi-Fi设置：只改 main/wifi.h

```c
#define CAMERA_WIFI_ENABLE 0
#define CAMERA_WIFI_SSID "你的2.4GHz网络名称"
#define CAMERA_WIFI_PASSWORD "你的Wi-Fi密码"
#define CAMERA_WIFI_CONNECT_TIMEOUT_SECONDS 20
```

- `CAMERA_WIFI_ENABLE=1`：先连接Wi-Fi，连接或授时失败则关闭Wi-Fi、切换4G；上传传输失败也可回退4G。
- `CAMERA_WIFI_ENABLE=0`：跳过Wi-Fi连接和等待，直接初始化4G。需要可用SIM卡和蜂窝网络。
- 超时范围5～60秒，默认20秒。仅支持2.4GHz，使用DHCP，不提供设备热点。
- 当前默认关闭Wi-Fi。4G入网失败后按错误间隔休眠，下次唤醒继续使用4G。修改设置后重新编译并烧录才生效。

`wifi.h`是唯一的Wi-Fi设置入口。`demo.c`将这些设置交给网络模块。

## 编译、烧录与串口

当前Windows脚本使用 `C:/idf_audio_camera` 中的ESP-IDF 4.4工具链。在firecode项目根目录运行：

```powershell
& '.\audio_camera\build_upload.ps1'
& '.\audio_camera\flash_firmware.ps1' -Port COM3
python '.\audio_camera\device_monitor.py' --port COM3 --seconds 120 --log '.\audio_camera\build\device-monitor.log'
```

编译输出 `build/audioCamera.bin`；烧录脚本读取本轮生成的 `build/flash_args`，同时使用正确的Bootloader、分区表和应用，避免手动混用旧偏移或Flash频率。先确认实际串口，编译不会自动烧录。

通用ESP-IDF终端也可进入本目录执行 `idf.py build`，再用 `idf.py -p COM3 flash monitor`。Flash保留当前DIO/20MHz、8MB和自定义分区；PSRAM保留八线40MHz。

## 实现与参数

| 文件 | 职责 |
| --- | --- |
| `main/main.c` | NVS、网络基础设施和应用任务启动 |
| `main/demo.c` | 拍照上传流程、休眠、原有硬件控制 |
| `main/wifi.h`、`main/wifi.c` | 用户Wi-Fi设置及STA连接／关闭 |
| `main/camera_network.c` | Wi-Fi／4G选择、回退、授时与HTTP传输分发 |
| `main/modem_start.c`、`modem_clock.c`、`modem_http.c` | 4G启动与入网、真实时间、原生HTTP传输 |
| `main/camera_image.c` | 自动曝光、增益、白平衡与PWM补光，保存并上传实际选中的JPEG |
| `main/upload_response.c`、`remote_config.c` | 上传确认、远程配置校验、NVS保存与回执 |
| `main/gy_gpio.c` | GPIO辅助控制 |

图像设置在 `idf.py menuconfig → Camera image`，包括增强开关、亮度、曝光目标和预热帧数。补光GPIO46；曝光上限和增益上限位于camera_image.c。程序选取图片的启发式评分用于拍摄选图，与服务器识别置信度不是同一指标。

上传默认ID在 `main/demo.c` 的 `CAMERA_UPLOAD_CLIENT_ID`，默认上传URL同样在demo.c，使用支持远程配置的 `audio_camera2.php`；授时服务器在 `menuconfig → Camera upload`。修改默认ID并重新编译烧录，会覆盖当前有效ID并清理旧待回执；默认ID不变时，保留服务器已设置的ID。修改ID保留当前上传URL，默认URL变化不覆盖已保存的服务器地址。服务器返回的休眠间隔单位为分钟。

网络正常路径：唤醒 → Wi-Fi或4G → 真实授时 → 拍照 → 上传前再次检查网络和时间 → 上传确认 → 关闭摄像头／补光／网络 → 深睡。没有有效网络时间时取消上传，按错误间隔休眠。

设备改址的部署要求、回执恢复和验证方法见 [REMOTE_CONFIG.md](REMOTE_CONFIG.md)。
