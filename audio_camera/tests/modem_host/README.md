# 烧录后的 4G 自检与故障处理

## 注册失败时先选菜单 5

1. 保持设备供电、天线和 USB 连接稳定，关闭占用串口的程序。双击 [check_4g.cmd](../../check_4g.cmd)，选 **5**，输入设备端口。命令行可运行 `.\check_4g.cmd --port COM3 --repair`。程序不写入固件。
2. 设备复位后，程序等到 `CELLULAR_CHECK_READY` 才发送一次固定请求。首次使用需安装支持该功能的新版固件。只有看到 `CELLULAR_CHECK_BEGIN` 才能确认本轮不拍照。旧固件、串口被占用或握手失败时设备可能照常上传。
3. 等待结果。ML307 在未注册且空闲时会查询可见运营商，包含 `COPS?` 返回 `no network service` 的场景。已知手动选网、正在搜索或明确被拒时跳过扫描。扫描指令最多等 25 秒，不改变频段、APN 或 PIN。
4. 新版在授时成功后读取有效上传主机（新烧录时使用源码地址，后续使用 NVS 地址），使用和照片上传相同的连接 1 实测 TCP，失败时执行分级恢复。看 `UPLOAD_PROBE ... result=ESP_OK`。只有 `TIME_SYNC_OK` 的旧日志只能说明授时成功。端口连通不代表 PHP 已收到照片。

菜单 5 通过后不需要重新烧录。设备按正常间隔休眠，下次唤醒恢复业务。若持续提示无服务，先看是否出现 OPERATOR_SCAN。扫描成功但没有可用网络时，在同一位置用已知可用的板或卡做对照。不要连续复位打断搜网。

脱机和菜单 5 共用 ML307 入网流程。先等自动附着，成功即返回。15 秒后仍空闲才尝试一次只读扫描，再等 10 秒。按需请求附着和重启射频各一次。自动选网返回 ERROR 后继续检查 CGATT，不能单凭 ERROR 判断注册失败。若已读卡后连续 AT 超时，检查 MODEM_POWER_CYCLE 后的新结果。

脱机连续入网失败时，休眠下限依次为 1、2、4、8 分钟，之后维持 8 分钟。服务器配置的错误休眠时间更长时沿用该值。入网成功清零，计数只存在 RTC 内存。

## 用菜单 6 检查压力表照片

对准压力表后，关闭其他串口程序，选择 6 并确认端口，或运行 `.\check_4g.cmd --port COM3 --photo`。需支持 `CELLULAR_CHECK_READY photo=1` 的固件。请求生效后，相机只回传所选 JPEG，不连接服务器。等待显示文件路径后再拔 USB。打开 `build/photo-*.jpg` 检查指针两侧和色区是否可辨。时间字段 capture_ms 不含 USB 传图。旧固件或复位后握手失败可能启动正常业务并上传。测试模式只对本轮有效。

## 自己定位和修改代码

先用已有日志练习。在项目根目录打开 PowerShell，每次只改一个原因对应的代码。下列前两条命令不连接设备。

```powershell
.\check_4g.cmd --log .\build\4g-20261225-191641-405712.log
.\check_4g.cmd --test
```

**先看最早失败的阶段。** 这份日志显示 ML307R 两次都能读 SIM 身份，`CEREG: 3,0` 的第二个数字 0 才是注册状态。全程 `CGATT: 0`，`CSQ: 99,99` 表示未知。主动附着返回 OK 后仍无数据附着。约 173 秒后按错误设置休眠 30 分钟。没有进入图片传输阶段，调整上传超时不会改善这次故障。日志没有设备 ID，不能据此把故障归到某块板。

| 看到什么 | 代码检查点 | 下一步 |
| --- | --- | --- |
| SIM 丢失、PIN 或 PUK | [wait_sim_ready](../../main/network/modem_start.c) | 断电查卡座，换卡对照。禁止猜 PIN，不要缩短等待来掩盖掉卡 |
| SIM 可读，状态 0，无服务，未出现 OPERATOR_SCAN_BEGIN | [survey_operators](../../main/network/modem_start.c) | 旧代码在 COPS? 失败时直接返回。新版只对明确的无服务回复放行一次只读扫描。测试见 test_modem.c 中的 no_service |
| 扫描返回 ERROR 或超时 | [survey_operators](../../main/network/modem_start.c) | 先区分命令失败和有效的空列表。核对模组型号、供电和天线。同地点用可用设备作对照 |
| 能扫到运营商但未注册 | [ensure_attachment](../../main/network/modem_start.c) | 搜到网络不等于允许入网。查看状态 3 的 type 和 cause，向运营商确认卡状态、区域及机卡绑定 |
| 授时通过但 socket=1 超时或 559 | [open_socket](../../main/network/modem_http.c) 和 [camera_modem_recover_upload](../../main/network/modem_start.c) | 核对 UPLOAD_PROBE 主机。若同时出现 CEREG: 0，先查掉网。保持注册才查目标主机和端口。不要反复加重试次数 |
| 已有 Sent，随后中断 | [send_data](../../main/network/modem_http.c) | 看每次 MIPSEND 实际接受字节和停滞时间。仅 UPLOAD_CONFIRMED 表示收图成功 |

**改代码的示范。** 在 [test_modem.c](test_modem.c) 搜索 `no_service`，模拟 `AT+COPS?` 返回无服务，再观察 `surveys==1` 的断言。若以后日志出现新的回复形式，先在模拟串口中复现，再修改对应解析条件。测试时确认正常业务不会执行长扫描，锁卡、拒绝注册也不会不断重启。不要把所有 ERROR 都当成无服务，不要以 AT 返回 OK 替代 CGATT 的实测结果。

**调整拍照。** 在 [dial_score.h](../../main/imaging/dial_score.h) 的 `dial_zone` 调整表盘位置和半径，`dial_next` 控制补拍，`dial_score` 控制最终排名。在 [camera_image.c](../../main/imaging/camera_image.c) 搜索 `max_candidates` 找到次数和时间限制。先看 CSV 中代表性样片的 median、glare_pct 和 edge_pct。若暗处表盘发黑而日志总是 stop，先小幅提高 median 的补光门槛，再回放白天样片，检查不必要的补光是否增加。已有图片不能预测一次新的拍摄，实测时同机位各留一张明亮、全暗和反光对照图。不要按文件名时间推定照明。

**复测顺序。** 运行离线测试，确认全部通过。查看 main/device_local.h 的 CAMERA_UPLOAD_CLIENT_ID 和 main/device_local.h 的 CAMERA_WIFI_ENABLE，再运行 `.\build_upload.ps1`。确认目标板和设备 ID 一致后才烧录。更新后先用菜单 5 验证，再按正常业务检查收图。不要用一台的默认 ID 固件批量覆盖其他设备。

## 命令行附加功能

以下命令保留给调试使用。`--reset` 会触发正常拍照上传，`--log` 只读取文件。原始日志可能含设备信息，请勿公开原文。

以下命令在 `audio_camera` 目录的 PowerShell 中执行，每次任选一条。将 COM3 和示例日志名换成实际值。

```powershell
.\check_4g.cmd --port COM3
.\check_4g.cmd --port COM3 --reset
.\check_4g.cmd --log ".\build\4g-示例.log"
.\check_4g.cmd --test
```

串口使用 115200 波特率。启动脚本优先使用本项目 ESP-IDF 的 Python，找不到时调用系统 Python。监听需要 pyserial。读取已有日志仅需 Python 3.8 或更新版本，也可以直接执行 `python check_4g.py --log 文件路径`。

## 故障对照表

| 工具结果或日志 | 先做什么 | 如何确认 |
| --- | --- | --- |
| 打不开串口、无输出 | 关闭其他监视器，拔插 USB 确认端口号，检查数据线。深睡时按 RST 会触发一次拍照上传 | 出现启动日志和 `NETWORK_SELECT: 4G` |
| 停在 `waiting for download` | 松开 BOOT，按 RST | 看到 `Project name: audioCamera` |
| 启动校验告警、版本不符 | 核对板号和编译目录，按下方步骤检查镜像。实时监听会比较板上版本与本地 ELF | 当前构建的 SHA256 前缀与串口打印一致 |
| `at_not_ready`、模组初始化失败 | 整板断电，检查模组电源及 UART。此板固件使用 GPIO45 供电控制，TX48、RX47 | 出现 `MODEM_DETECTED` 及型号 |
| SIM 未就绪、PIN 或 PUK | 断电后重插卡，用已知可用的卡对照。锁卡时向运营商核对解锁信息 | 出现 `MODEM_AT_READY` |
| 注册状态一直为 0 或 2，最终未附着 | 先等固件执行主动附着、射频恢复、自动选网。仍失败时检查天线、供电，换位置再测 | `DATA_ATTACHED`。开机短暂出现 0 后转 1 或 5 可以正常入网 |
| 状态 3 或注册被拒绝 | 记录 type、cause 和时间，在同一位置换卡，向运营商核对开通状态、设备绑定和区域覆盖 | 换卡前后对比注册结果。若同卡换板才恢复，继续排查原板、模组和天线 |
| 已注册但未附着 | 向运营商核对数据业务、流量和 APN。指令返回 OK 后仍须查询附着状态 | `CGATT: 1` 或 `DATA_ATTACHED` |
| 授时失败 | 检查编译电脑日期、授时服务器可达性和 HTTP Date。查看是否回退到运营商时钟 | 最终出现 `TIME_SYNC_OK`，允许使用已验证的 `operator-CCLK-advancing` |
| TCP 建连失败，伴随 `559`、`552` 或超时 | 核对保存的上传地址、服务端 80 端口和 `UPLOAD_LINK` 中的 IP 状态。等待分级恢复完成 | ML307 授时用连接 0，上传用连接 1。最终以 `UPLOAD_CONFIRMED` 为准 |
| 发送中断，曾伴随 `550` | 查看最后的 `Sent`、部分接收和缓冲区等待记录。换位置、供电和 SIM 卡逐项对照 | 新版会从确认的字节位置续发，连续 30 秒无进度结束本次发送。最终检查收图确认 |
| HTTP 有状态码但未确认 | 对照 `Active client_id`、实际 URL 和服务器日志，检查 HTTP 状态、JSON 的 code 和 imei | 固件确认时打印 `UPLOAD_CONFIRMED`。HTTP 200 本身只说明收到响应 |
| 已确认后长时间静默 | 查最后的 `Deep sleep for`，串口打印秒，服务器下发分钟 | 例如 86400 秒为 24 小时，等待定时唤醒 |

状态 0 表示尚未注册且未搜网，2 表示搜网中，1 和 5 分别表示本地和漫游注册。CSQ 99 表示信号未知。判断 550、552 时要结合失败阶段和前后回包。设备会自动重试，单次发送失败后仍可能收图成功。工具按每次启动分别报告，截断的日志会显示“待确认”。

### 如何看上传恢复日志

普通业务流程会自动执行以下步骤，无需打开串口。菜单 5 验证入网、授时和上传端口，实际图片上传可用命令行 --reset。

| 日志 | 含义 |
| --- | --- |
| `UPLOAD_RECOVERY stage=1` | 检查 SIM、信号、注册、附着和 IP。IP 查询不受支持时显示 unknown |
| `UPLOAD_RECOVERY stage=2` | 短暂等待并复查链路，网络已恢复则直接重传。只有出现 `RF_RESTART` 才表示实际执行了射频重启 |
| `UPLOAD_RECOVERY stage=3` | 单独断电 5 秒，重新初始化 UART 和模组，再验证附着 |
| `UPLOAD_RETRY` | 继续使用本轮的原始请求体和照片，等待服务器回执 |
| `UPLOAD_RECOVERY_FAILED` | 本轮恢复已停止，设备按错误间隔休眠。下一轮重新拍照 |

授时请求只读取 HTTP Date。看到 `Uploading` 表示图片连接已经打开，`Sent` 表示发送进度，最终收图以 `UPLOAD_CONFIRMED` 为准。ML307 图片连接的模组超时为 15 秒，主控最多等 17 秒。收到 HTTP 状态但业务未确认收图时，本轮停止重发，按错误间隔休眠，避免重复提交。

### 怀疑烧错固件时

核对 `main/device_local.h` 的默认设备 ID 和 `main/device_local.h` 的 `CAMERA_WIFI_ENABLE 0`。重新编译后查看 `build/flash_args`，核对引导程序、分区表、应用和 0x210000 install.bin。首次升级须完整烧录。每次按清单烧录都会恢复源码 ID 与 URL，启动时看 FIRMWARE_DEFAULTS_APPLIED 和 `Active client_id` 核对。

```powershell
.\build_upload.ps1
Get-Content .\build\flash_args
Get-FileHash .\build\audioCamera.elf
```

确定目标板及端口后，运行 `.\flash_firmware.ps1 -Port COM3`。脚本完成后会正常启动，可能拍照上传。新版不挂载 SD 卡。

## 离线回归测试

菜单 **4** 或 `.\check_4g.cmd --test` 执行日志诊断测试和固件 C 测试。仅运行其中一组时，在 `audio_camera` 目录分别执行以下命令。

```powershell
python -m unittest discover -s tests/modem_host -p test_check_4g.py
python tests/modem_host/run_tests.py
python tests/modem_host/run_remote_tests.py
```

日志诊断测试使用 Python 标准库。固件 C 测试需要 Windows 和 Visual Studio C++ 编译工具，通过 vswhere 定位 MSVC。各组测试均使用模拟数据，离线通过后还需用目标板确认现场网络。

## 覆盖范围

- 运行真实的启动、任务和休眠代码，模拟 GPIO18 低电平与定时唤醒、外设断电、拍照后断网及配置回执。硬件电流、唤醒电平和实际网络仍需上板确认。
- 配置测试使用生产代码和 cJSON，模拟 Flash 标记、NVS 提交失败、同版本重复烧录、服务器覆盖与回执重试。结果见 build/remote_config_tests/results.log。

- 编译实际的 `main/network/modem_at.c`、`main/network/modem_clock.c`。
- 使用模拟 UART、NVS、系统时钟及 HTTP 时间源，直接执行生产 `main/network/modem_start.c`。
- 单独使用模拟串口执行生产 `main/network/modem_http.c` 的原生 HTTP 授时和发送重试代码。
- 运行已有 `time_sync_diagnostics.h` 的全部断言，并补充回包分片、标识字段校验、型号时区规则及时间源校准测试。
- 通信流程覆盖卡状态、冷启动重连、拍照期间掉网、主动附着、拒绝原因、射频恢复、时间异常及 PPP 初始化等。
- 传输测试覆盖分片、ACK 顺序、缓冲区等待、授时连接迟到回包、550 和 552 错误，以及 64 KiB 之后从部分确认位置继续发送并读取 HTTP 回执。

产物及日志位于 `audio_camera/build/modem_host_tests/`，不加入ESP固件。

## 修复后的工作顺序

1. 控制模组供电，完整读取型号回包；初始化失败时报告GPIO/UART/AT阶段原因。
2. 检查SIM状态，不猜测PIN/PUK。ML307R/C走原生UART；其他既有型号保留对应通道。
3. 原生 AT 路径在拍照前等待附着，上传前再次检查。每次检查按状态尝试主动附着、射频恢复和自动选网。
4. 入网后重新读取CCLK，同时刷新CSQ、电压和缺少的IMEI、SN、ICCID、IMSI。非必要字段失败不取消图片上传。
5. 使用主、备用HTTP时间源交叉检查CCLK，按具体固件策略解释UTC或本地时区字段。未知固件需要独立时间验证后才能使用CCLK兜底。
6. HTTP不可用时，已知/已校准的CCLK还必须通过日期、历史可信时间下限、可用RTC一致性和时钟推进检查。
7. Wi-Fi/PPP的SNTP、HTTP授时也使用相同日期与历史时间下限检查；非法SNTP日期继续走HTTP兜底。
8. 有效授时后才组成图片上传时间；失败日志明确区分SIM、未附着、RF恢复、时间源和时钟异常。

正常启动和菜单 5 的首次附着预算均为 120 秒，含可选搜网。ML307C/R 持续缺卡、查询 SIM 超时或未附着时，固件会释放 UART1，经 GPIO45 断电 5 秒，再初始化一次并在 35 秒预算内复查附着。明确拒绝注册、PIN 或 PUK 锁定时跳过这次断电重试。以上时间不含模组上电、型号和 SIM 初始化。拍照前的授时和附着复查另有 120 秒，拍照后先检查当前链路。每次原生图片 TCP 上传有 240 秒预算，所有分块和零字节重试共同消耗该预算。

HTTP独立授时的时间下限存放在新的 `camera_clock` NVS命名空间，最多约每六小时写一次。构建日期仅用于拒绝明显陈旧的来源，永远不作为上传时间。保留的RTC只用于检查新来源是否偏离，不用于伪造授时。独立时间源均不可达时，CCLK兜底仍依赖已经验证的固件时钟行为；本地模拟不能证明运营商授时质量。

命令行诊断返回码为 0（已确认）、1（至少一轮失败）、2（未能确认）或 3（端口或文件错误）。多轮日志中有失败时优先返回 1，其他情况取最后一轮结果。
