# Firecode 固件副本指南

这里是部署包内的固件源码副本（v5.0 · ESP32-S3 · ESP-IDF 4.4.7），用于随服务一起交付、编译和烧录。业务流程与本地包 `firecode/audio_camera` 相同：定时或 GPIO18 低电平唤醒，授时后拍照，选一张 JPEG 上传，收到回执后深睡。先读 [README](README.md)，菜单、日志和故障对照见 [串口自检说明](tests/modem_host/README.md)。本目录属于 `firecode/部署` 仓库，仓库约定见上一级 [AGENT.md](../AGENT.md)。

## 与本地包的差异

| 本地包独有 | 说明 |
| --- | --- |
| `main/device_local.h` | 本机设备号、上传地址、授时主机和回包密钥，不随包发布 |
| `.vscode`、`.clangd` | 编辑器配置 |
| `CODE_REVIEW.md` | 代码审查记录 |
| `sdkconfig.old` | 旧配置备份 |
| `managed_components` | 组件管理器缓存 |
| `main/inc`、`components/components/usb/iot_usbh_modem/src` | 空目录 |

`main/`、`components/`、`tests/`、`partitions.csv`、`sdkconfig.defaults`、构建与烧录脚本和本地包逐文件一致。`main/legacy`（旧按键代码）和 `main/inc` 不参与编译，`main/CMakeLists.txt` 只登记实际编译的源文件。

## 使用前

1. 由 [device_local.example.h](main/device_local.example.h) 复制出 `main/device_local.h`，填写设备号、上传 URL 和授时主机。该文件被仓库忽略，不要提交。
2. 核对 [build_upload.ps1](build_upload.ps1) 与 [flash_firmware.ps1](flash_firmware.ps1) 中的 ESP-IDF 工具链路径（`C:/idf_audio_camera`）。
3. 先跑离线回归再构建：

```powershell
python -m unittest discover -s tests/modem_host -p test_check_4g.py
python tests/modem_host/run_tests.py
python tests/modem_host/run_remote_tests.py
```

后两条需要 Windows 和 Visual Studio C++ 生成工具（通过 vswhere 定位 MSVC）。`run_tests.py` 需出现 `AT_AND_CLOCK_PARSERS_PASS`、`MODEM_WORKFLOW_PASS`、`HTTP_TRANSPORT_PASS`、`DIAL_PASS`、`CYCLE_PASS`、`REPLY_AUTH_PASS`；`run_remote_tests.py` 需出现 `test_remote_config.c` 里的全部 `PASS ` 标记。产物在 `build/`，不进入固件镜像。

4. `.\build_upload.ps1` 后按 `build/flash_args` 完整烧录：`.\flash_firmware.ps1 -Port COM3`。烧录会写入引导程序、分区表、应用和 `0x210000` 的 `install.bin`（内容须为 `NEW1`），恢复编译时的设备号和服务器地址，并触发一次拍照上传。烧录前确认目标板和端口。

## 上板验证

| 想确认什么 | 命令 | 通过标志 |
| --- | --- | --- |
| 离线测试 | `.\check_4g.cmd --test` | 全部通过 |
| 入网、授时和上传端口 | `.\check_4g.cmd --port COM3 --repair` | `CELLULAR_CHECK_PASS` |
| 本地取图 | `.\check_4g.cmd --port COM3 --photo` | `build/photo-*.jpg` 中指针与色区可辨 |
| 真实上传与休眠 | `.\check_4g.cmd --port COM3 --reset` | `UPLOAD_CONFIRMED` 后出现 `Deep sleep for` |

维护命令会复位设备，握手窗口很短，错过时设备会照常拍照上传。端口连通不代表服务器已收图。

## 修改与同步

- 上传字段、收图确认、远程配置和签名回包的约定与本地包一致，开发说明见 `firecode/audio_camera/AGENT.md`。两处都要改时先确定以哪一处为准，再同步另一处，不要只改一处。
- 包内没有设备标识、密钥和真实日志，示例值只写在 `main/device_local.example.h`。
- 不要提交固件产物、串口日志和真实设备标识。
