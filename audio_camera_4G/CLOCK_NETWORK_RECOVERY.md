# 取时再次失败：2026-12-03 下午实机排查

本次设备上传 ID 为现有设置 `431-A`，模组 IMEI 为 `866161080007456`。Flash 配置保留 DIO/20MHz。

## 直接原因

`build/com3-clock-recurrence-reset.log` 记录到 SIM READY、CFUN 1、CSQ 99,99、CEREG 0,0、CGATT 0。拍照后仍未附着移动数据，所以备用授时服务器没有被访问，设备按原策略进入 120 秒错误休眠。此结果只能证明该设备当时未入网，不能推断 SIM 卡本身不支持上网。

扩展日志读到 `COPS: 0`（自动选网），`AT+CEER` 在此固件返回 ERROR，因此本次无法从扩展原因命令获得拒绝原因。

## 程序修改

- `main/modem_start.c`：移动数据附着等待增加明确日志；初次等待 20 秒仍未入网时，在预算允许且 SIM READY 的条件下，进行一次 `CFUN=0`、`CFUN=1` 射频重新注册，再限时等待数据附着。即使关闭射频回包丢失，仍会尝试重新开启。
- 读取 `COPS?`；仅当模组明确处于 mode 2（已注销、不选网）时请求自动选网。不会更改 APN、SIM PIN 或频段设置。
- 数据附着成功后继续现有 HTTP Date 备用授时。未附着则输出 `TIME_SYNC_BLOCKED_NO_DATA`，与日期解析或服务器响应失败区分。
- `main/demo.c`：上传前同步预算由 60 秒改为 90 秒，给重新注册预留时间；仍受限时控制，失败仍按服务器保存的错误休眠间隔处理。
- 网络诊断增加 COPS 和 CEER。所有诊断故障注入开关均保持 OFF。

## 已验证

编译及 COM3 烧录校验通过。`build/com3-clock-recovery.log` 中：

1. 启动及拍照后持续未附着，实际触发 `NETWORK_RECOVERY`。
2. `RF disable: ESP_OK`、`RF enable: ESP_OK`。
3. 约 33 秒后 `DATA_READY`，CGATT 确认已附着移动数据。
4. HTTP 主来源取得 `2026-12-03 16:43:05 CST`，之后才允许上传。
5. 首次 TCP 建连超时，第二次成功发送图片。
6. 从服务器取回 `audio_camera/431-A/2026-12-03_16_43_05.jpg`，JPEG 大小 192371 字节，与设备选中的原始 JPEG 一致。本轮监视窗口未覆盖最后回执，因此这一步只确认图片实际已在服务器保存。

真实故障在设备上复现并恢复，没有使用模拟网络响应或虚构时间。射频重启为何能恢复入网的底层原因尚未确定；这不是对任意天线、覆盖或 SIM 问题的保证。

用户确认主天线已接好，设备位置与此前正常上传的位置相同。随后复位验证中，运营商时钟直接恢复可用；串口记录时间为 `2026-12-03 16:47:24`。服务器返回 `HTTP 200 / code=OK / imei=431-A`，随后进入 3600 秒休眠。重新取回服务器原图 `build/clock-recovery-final.jpg`，大小 192361 字节，与所选 JPEG 一致。

修改前源文件位于 `build/before-clock-recovery/`，差异为 `build/clock-recovery.patch`，服务器取回样图为 `build/clock-recovery-upload.jpg`。

正式应用 SHA-256：`66EDC88700FA8B6A6066A0C6CA4562D3603E87D1DC8C83CBD1EB8DBA48897EDC`。
