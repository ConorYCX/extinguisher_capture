# 备用网络授时：2026-12-03

> 下午再次出现取时失败，已定位为模组持续未附着数据并增加一次射频重新注册，当前同步预算为 90 秒。实测见 [CLOCK_NETWORK_RECOVERY.md](CLOCK_NETWORK_RECOVERY.md)。

## 授时顺序

当前 ML307R 使用 AT 原生 TCP，没有可供 ESP32 SNTP 使用的 PPP 网络接口。本次实现 HTTP 响应头授时，直接复用模组 TCP，服务器 PHP 无需改动。

1. 启动时仅用 2 秒探测运营商时钟，避免长时间阻塞启动。
2. 拍照后、上传前重新取时，整个过程预算 60 秒。先用最多 3 秒读取 `AT+CCLK?`。有效时采用已有 ML307R 固件的 UTC 字段规则。
3. 运营商时间无效时，最多等待 20 秒检查 `AT+CGATT?`。SIM 已识别不代表已附着移动数据。未附着就退出，不把默认时钟当成真实时间。
4. 数据已附着时，通过 TCP/80 对主授时服务器发 `HEAD /`。读取完整 HTTP 头中的 `Date: ... GMT`，将 UTC 转换为北京时间。主服务器默认 `118.31.169.196`，不依赖 DNS。
5. 主服务器连接、响应或日期校验失败时，尝试第二来源 `www.baidu.com`。每个来源最多 15 秒，受总预算约束。
6. 只有取得有效时间后才生成上传时间字段并发送图片。全部失败则释放图片与缓冲区，按错误间隔休眠，下次重试。不使用编译时间、开机秒数、默认日期或随机标识替代真实时间。

请求携带 `Cache-Control: no-cache, no-store` 和 `Pragma: no-cache`，只读取服务器头，不上传图像、不创建数据库记录。接受 HTTP 2xx～4xx 中有效的 Date；例如 HEAD 返回 400/404 也可以带真实服务器时间。拒绝 5xx、缺失/重复/非法日期、非 GMT 时间、星期不匹配、未收齐的响应头以及 Age 大于 0 的缓存响应。不会从响应正文中搜索日期。

这是服务器通过 HTTP 提供的真实时钟，依赖服务器时钟准确及传输链路，未实现 TLS 时间认证；不是毫秒精度授时。

## 配置和代码

- `menuconfig → Camera upload → Primary HTTP time server` / `Secondary HTTP time server` 可修改来源。仅支持主机名或 IPv4、端口 80；第二来源留空可禁用。
- `main/modem_clock.c`：运营商日期和 HTTP Date 的校验与 UTC 转换。
- `main/modem_http.c`：备用 HEAD 请求、收齐响应头及 TCP 清理。完整请求小于 256 字节，检查模组是否完整接受发送；发送 ACK 后已经到达的 HTTP 字节会保留。
- `main/modem_start.c`：运营商优先、移动数据附着检查、两个 HTTP 来源的限时切换。
- `main/demo.c`：上传前授时预算改为 60 秒，保持真实时间上传门槛。

TCP 建连收到非零 `+MIPOPEN` 结果时，现在立即报告连接失败，避免无意义地等待完整超时。授时和上传串行访问同一 UART，不新建竞争串口的后台任务。

保留现有上传 ID `427-429-B`、相机参数、服务器接口和服务器返回的休眠间隔。Flash 配置继续为 DIO/20MHz。

## 检查和测试

日期解析回归在真实 ESP32-S3 上运行，日志 `build/com3-fallback-diagnostic.log` 包含 `HTTP_DATE_REGRESSION_PASS` 和 `CLOCK_REGRESSION_PASS`。覆盖非法日期、闰日、时区、截断头、正文中的伪 Date、缓存 Age、重复日期头和错误星期。

第一轮强制忽略 CCLK，设备通过真实 4G 链路访问主来源，取得 `2026-12-03 11:29:22`，随后以该时间上传。服务器返回 `HTTP 200 / code=OK / imei=427-429-B`，确认图片接收，然后进入 3600 秒休眠。该测试未向模组写入虚构的 RTC 日期。

第二轮同时模拟运营商时间无效和主来源失败，日志 `build/com3-fallback-secondary.log` 确认程序切换到 `www.baidu.com`，通过真实 4G TCP/DNS 得到 `2026-12-03 11:32:43` 后才开始图片上传。主来源失败为显式故障注入，第二来源的响应及时间不是模拟数据。

第二轮服务器同样返回 `HTTP 200 / code=OK / imei=427-429-B`，回显 `time=2026-12-03 11:32:43`，随后进入 3600 秒休眠。两条备用来源均已验证“取得真实时间 → 图片上传 → 服务器确认 → 休眠”的完整流程。

诊断编译选项均默认 OFF：

- `CAMERA_TIME_DIAGNOSTIC`：运行解析回归并模拟启动取时失败。
- `CAMERA_TIME_FORCE_HTTP`：模拟运营商默认时间，要求使用真实 HTTP 授时。
- `CAMERA_TIME_FAIL_PRIMARY`：模拟主授时来源失败，要求第二来源返回真实时间。

这些选项只用于验证错误分支，正式构建必须全部关闭。

正式固件通过 `flash_firmware.ps1 -Port COM3` 烧录并完成 Flash 哈希校验。CMake 缓存中的三个诊断选项均已设为 OFF，Flash 保留 DIO/20MHz。日志 `build/com3-fallback-final.log` 中，运营商时钟恢复有效，程序在上传前选择 `source=operator-CCLK`，使用时间 `2026-12-03 11:37:55`，验证优先路径仍正常。

正式轮次服务器返回 `HTTP 200 / code=OK / imei=427-429-B / time=2026-12-03 11:37:55`，随后进入 3600 秒休眠。三轮实机测试均确认上传成功，串口监视已结束。正式应用 SHA-256 为 `9BB4F6A64B8CF9E809F2FD86D2E4A22C99F097D80A20B70FD2600F316432F0B3`。

测试汇总在 `build/fallback-time-results.json`，主要代码差异在 `build/fallback-time-fix.patch`。

本次修改前备份在 `build/before-fallback-time/`。旧的 `TIME_SYNC_FIX.md` 描述的是未增加备用授时前的版本。
