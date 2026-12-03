# 启动时分区表越界错误：2026-12-02

## 实测结论

Bootloader 报 `partition 0 invalid - offset 0x20150aa ...`，启动在加载应用之前失败，导致反复复位。

通过 COM3 直接读出 Flash 0x8000 起的 4096 字节，保存为 `build/device-partition-before-repair.bin`。分区表能通过 MD5 和结构校验，与 `build/partition_table/partition-table.bin` 一致。实际第一项 NVS 为 offset 0x9000、size 0x6000；factory 为 offset 0x10000、size 0x100000，没有越界。当前启用 SDK 的 single-app 分区方案，根目录的自定义 `partitions.csv` 未启用。

设备 Bootloader 也与构建文件一致。干净重编译 Bootloader、保持 DIO/80MHz，错误继续复现。改为 40MHz 后能解析分区表，但仍偶发应用 checksum 失败，之后才启动。最终将 Bootloader 和应用统一重新构建为 DIO/20MHz，并使用构建环境匹配的 esptool 烧录，通过了连续四次复位测试。

这支持“当前板卡在较高 Flash 频率下运行时读取不稳定”的判断，不支持“分区表实际超出 16MB”或“已证明 Flash 芯片损坏”的判断。供电、走线、芯片和读取时序的具体成因尚未通过仪器测量确认。用户确认本次为电脑 USB 供电。

## 已修改

`sdkconfig` 和 `sdkconfig.defaults` 固定 `CONFIG_ESPTOOLPY_FLASHFREQ_20M=y`。生成的 `build/flash_args` 使用 DIO、20MHz、16MB。PSRAM 保留原八线 40MHz 配置。

本次只写 Bootloader（0x0）和应用（0x10000），保留分区表和 NVS，没有执行整片擦除。

## 后续编译与烧录

```powershell
./build_upload.ps1
./flash_firmware.ps1 -Port COM3
```

新脚本读取构建生成的 `build/flash_args`，将同一构建的 Bootloader、分区表、应用按生成地址烧录，避免手工命令遗留 `--flash_freq 80m`。不要将 app-only 的 `audioCamera.bin` 写到 0x0；它应写到 0x10000。

也可以在匹配 ESP-IDF 4.4.7 的终端执行 `idf.py -p COM3 flash`。不要切换到电脑上的其他 IDF 主版本后复用同一个 build 目录。

## 验证

- `build/flash-20m-final.log`：Bootloader 和应用写入、哈希校验通过。
- `build/boot-20m-test1.log` 至 `build/boot-20m-test4.log`：每次均只有一次 Bootloader 启动，成功加载应用并进入 main，没有分区表越界、checksum 或 SHA 校验错误。第一轮还确认 PSRAM memory test OK。
- 该验证限于四次软件复位，不是长时间温度/供电变化测试。频率降低会影响 Flash 读取吞吐。
- 分区表故障前的 Bootloader 区域备份在 `build/device-bootloader-before-repair.bin`，失败构建备份在 `build/bootloader-failing.bin` / `.elf`。

当前应用 SHA-256：`B64C84FB17FD0F4FFC55304114B000C27E348D6FBE76982C22D4F425E089C6E1`。
当前 Bootloader SHA-256：`9906742DF2C9A56B80FA06349832029823CBE1D4DF23E65A0CCE8FE6FA38BB40`。

这次启动修复与此前 SIM 未入网、无网络时间的问题相互独立；不代表本轮重新验证了图片上传。
