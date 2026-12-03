# 拍照后 time_stamp err 修复

> 2026-12-03 已增加备用 HTTP 授时，当前策略与验证见 [TIME_FALLBACK.md](TIME_FALLBACK.md)。下面保留此前问题和实测记录。

2026-12-02。

## 原因

ML307R 原生 TCP 路径不运行 SNTP 后台任务。旧代码启动时只发送一次 `AT+CCLK?`，并且只读取一次 UART；如果模组尚未获得网络时间、回包分段或命令回包未到齐，系统时间没有设置成功。之后 `timeinfo` 只在启动流程中读取一次，拍照后的循环重复检查同一个旧值，不会重新查询模组。旧循环连续失败 10 次后进入错误休眠，并非持续进行有效的取时重试。

## 新行为

- `main/modem_start.c`：新增 `camera_modem_sync_time()`，累计 UART 回包至完整 `OK` 或明确错误，再解析日期。启动时尝试 2 秒；拍照后、任何 HTTP 图片上传前重新同步，最多等待 30 秒。只在尚未开始 HTTP 时访问同一个模组 UART，避免并发混用 AT 回包。
- `main/modem_clock.c`：校验年、月、日、闰日、时分秒和时区字段，拒绝默认日期、非法日期和截断日期。UTC 转换不临时改动进程时区。保留已经实测的 ML307R-DC-MBRH0S01 行为：CCLK 字段本身为 UTC，即使后缀显示 +32，也不再减去 8 小时；显示与上传使用北京时间。
- 模组默认的 `70/01/01` 按 1970 年处理并拒绝，不误认为 2070 年；时间范围受 ESP-IDF 4.4 的 32 位 `time_t` 限制，最高支持到 2037 年末。
- `main/demo.c`：使用本次成功同步后的 `time(NULL)` 和局部日期快照生成上传时间，不再依赖共享旧 `timeinfo`。普通 PPP/SNTP 路径也改为循环读取当前系统时钟，最多等待 30 秒。
- 严格遵守“上传必须带真实时间”：取时失败不上传，不使用开机秒数、编译时间、随机标识或虚构日期。释放图片与上传缓冲区后，按错误休眠时间进入深睡，下次唤醒重新取时。
- 上传时间格式保持 `YYYY-MM-DD HH:MM:SS`，接收端无需修改。

这是从模组获取并进行格式/范围校验的网络时钟，不包含额外的独立授时认证。若运营商长期不提供有效时间，将按上述策略拒绝上传。

## 回归检查

`tests/time_sync_diagnostics.h` 提供可选的设备检查，覆盖默认日期、非法月日、非闰年 2 月 29 日、小时/分/秒越界、时区越界、截断回包、合法闰日及 UTC/时区转换。

`CAMERA_TIME_DIAGNOSTIC` CMake 选项默认 OFF。诊断固件还模拟启动取时未成功，使系统时钟保持未初始化，随后必须从真实模组重新取时才能通过上传门槛。正式部署保持该选项 OFF。

实机诊断日志 `build/com3-time-diagnostic.log` 已确认：

- `CLOCK_REGRESSION_PASS`：日期解析检查通过。
- `CLOCK_TIMEOUT_PASS`：启动时无有效时间，限时退出，未使用默认日期。
- 拍照后真实查询成功：`Network time synchronized: 2026-12-02 20:14:20 CST`。
- `Upload time verified: 2026-12-02 20:14:20` 后才尝试图片上传。
- 该诊断轮次 TCP 建连返回 `+MIPOPEN: 0,559`，未收到 HTTP 响应，三次失败后进入 1800 秒错误休眠。这是独立的连接失败，不能记为图片上传成功。

服务器接口经电脑 HEAD 请求返回预期的参数错误 HTTP 400，服务器 Date 为 `Wed, 02 Dec 2026 12:17:14 GMT`，证明当时电脑可访问该接口；不代表模组侧 TCP 连通。

正式固件日志 `build/com3-time-final.log` 捕获到真实故障：模组启动后及拍照后持续返回 `+CCLK: "70/01/01,00:01:28+32"` 一类默认时钟。新程序重试 30 秒后输出 `Real time unavailable after 30s: upload cancelled; retry after error sleep`，没有发起图片上传，然后进入 1800 秒错误休眠。最后加入 SIM/网络状态诊断并重新编译烧录，默认关闭所有故障模拟。

修改前备份位于 `build/before-time-fix/`。本次保留现有上传 ID `433-435-A`，未修改服务端、相机自适应参数和休眠间隔配置。

## 运营商时间与 SNTP 的区别

运营商下发的时间由模组通过 `AT+CCLK?` 返回，并非 SIM 卡内的独立时钟。运营商未提供时间时，已注册且数据可用的 4G 链路仍可能正常传输。SNTP 需要可用的 IP/UDP 链路：当前 ML307R 使用原生 TCP AT，ESP32 没有 PPP 网络接口，因此没有自动回退到 ESP32 SNTP；本次不宣称新增了 SNTP 授时。

`build/com3-time-final2.log` 中 SIM 返回 `+CPIN: READY`，启动网络状态为 `+CEREG: 0,0`、`+CGATT: 0`。设备随后持续返回默认时钟，上传前重试 30 秒后取消上传、进入 1800 秒休眠。SIM 能被识别不代表移动数据已经可用。最后一版同时在启动取时失败和上传前取时超时时记录 CPIN、CFUN、CSQ、CEREG、CGATT，供进一步排查射频模式、信号和入网状态。

最终固件 `build/audioCamera.bin` 已编译并通过 COM3 烧录，Flash 校验通过，`CAMERA_TIME_DIAGNOSTIC=OFF`。`build/com3-time-network-final.log` 确认射频功能 `CFUN: 1`、信号 `CSQ: 99,99`、SIM `READY`、注册状态 `CEREG: 0,0`、数据附着 `CGATT: 0`。上传前取时超时后再次记录状态，取消上传并深睡 1800 秒。该状态下尚未证明 4G 可传输，不能把本轮记为上传成功。建议排查天线连接、现场覆盖与 SIM 服务。

最终固件 SHA-256：`E48AC753A18F0FA1899F4C8CBC7C04606BC40E2C196A5FE3E418A03E0A590824`。代码差异保存为 `build/time-sync-fix.patch`。串口监视已结束。
