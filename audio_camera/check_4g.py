"""ESP32-S3 camera 4G check. Replay and unit tests require no serial device."""
import argparse
import base64
from datetime import datetime
import hashlib
from pathlib import Path
import re
import subprocess
import sys
import time

from device_monitor import board_uart

ROOT = Path(__file__).resolve().parent
BUILD = ROOT / "build"
PASS, FAIL, INCOMPLETE, ERROR = range(4)
ANSI = re.compile(r"\x1b\[[0-9;]*[a-zA-Z]")
SLEEP = re.compile(r"Deep sleep for (\d+) seconds")
ACCEPTED = re.compile(r"UPLOAD_CONFIRMED:|Image upload accepted, HTTP 2\d\d")
FAILURE = re.compile(
    r"(?:MODEM_FAILED|SIM_NOT_READY|NETWORK_FAILED|TIME_SYNC_FAILED|"
    r"CELLULAR_CHECK_FAILED|No network available|Real time unavailable)[^\n]*?reason=([\w-]+)"
)
# Only print selected fields. UART logs may contain the server response and SIM data.
PROGRESS = re.compile(
    r"UPLOAD_PROBE host=[\w.-]+ socket=1 result=\w+|\+CME ERROR: no network service|"
    r"UPLOAD_(?:RECOVERY|RETRY|RECOVERY_FAILED|TRANSPORT_FAILED) stage=\d+|"
    r"UPLOAD_LINK CSQ=\d+ registration=-?\d+ ip=\w+|TCP open rejected: socket=\d+ code=\d+|"
    r"CELLULAR_CHECK_(?:READY|BEGIN|PASS|FAILED)|MODEM_POWER_CYCLE reason=\w+|"
    r"SIM_IDENTITY readable=\d|OPERATOR_SCAN(?:_BEGIN| result=\w+)|"
    r"SIM_NOT_READY reason=\w+|\+CME ERROR: SIM not inserted|\+CSQ: \d+,\d+|"
    r"NETWORK_SELECT: (?:4G|Wi-Fi)|MODEM_DETECTED firmware=[\w.-]+|"
    r"REGISTRATION state=\d+ type=-?\d+ cause=-?\d+|DATA_ATTACHED|"
    r"ATTACH_REQUEST result=\w+|RF_RESTART off=\w+ on=\w+|AUTO_SELECTION result=\w+|"
    r"Adaptive capture: sensor=\w+|TIME_SYNC_OK|Uploading \d+ bytes|Sent \d+ bytes|"
    r"TCP send (?:buffer full|stalled)[^\n]*? at \d+ bytes|"
    r"\+CME ERROR: \d+|Upload attempt failed: \w+, HTTP \d+|UPLOAD_CONFIRMED"
)


def clean(data):
    if data.startswith((b"\xff\xfe", b"\xfe\xff")):
        text = data.decode("utf-16", errors="replace")
    else:
        text = data.decode("utf-8", errors="replace")
    return ANSI.sub("", text).replace("\x00", "").replace("\r", "")


def cycles(text):
    """Separate resets even when the monitor missed part of a boot banner."""
    lines = []
    for line in text.splitlines():
        if "ESP-ROM:" in line or re.match(r"^Boot \d+$", line) or "cpu_start: Project name:" in line:
            if any(re.search(r"NETWORK_SELECT:|modem_|demo:|panic|Brownout|UPLOAD_CONFIRMED|"
                             r"DATA_ATTACHED|NETWORK_FAILED|MODEM_FAILED|Upload attempt failed", item)
                   for item in lines):
                yield "\n".join(lines)
                lines = []
        lines.append(line)
        if SLEEP.search(line):
            yield "\n".join(lines)
            lines = []
    if any(line.strip() for line in lines):
        yield "\n".join(lines)


def network_error(reason):
    if reason == "probe_upload_failed":
        return "授时成功，上传端口建连失败", "核对 UPLOAD_PROBE 的主机、80 端口和重试时的注册状态。559 仅说明连接失败。"
    if reason == "probe_config_failed":
        return "无法读取上传地址", "检查 NVS 中的上传配置和固件默认地址，保留原配置，不要整片擦除。"
    if reason == "probe_http_failed":
        return "已附着，主服务器 HTTP 探测失败", "检查授时主机、80 端口和 HTTP Date，查看 HTTP_TIME_FAILED。"
    if reason == "probe_unsupported":
        return "该模组不支持独立 HTTP 测试", "可使用命令行 --reset 验证正常业务，会触发拍照上传。"
    if reason == "sim_missing":
        return "模组未检测到 SIM 卡", "完全断电后检查卡座接触和卡方向，重新插卡。仍失败时用已知可用的卡换板交叉测试。"
    if reason in ("sim_pin_required", "sim_puk_required"):
        return "SIM 卡已锁定", "联系运营商核对 PIN/PUK，解锁后复测。"
    if reason == "sim_not_ready_or_at_timeout":
        return "SIM 状态查询未完成", "检查 CPIN 和 AT 超时记录。若此前已读卡，先检查模组供电和串口响应，超时本身不能证明缺卡。"
    if reason.startswith("sim_"):
        return "SIM 卡未就绪", "断电后检查卡方向和接触，换已知可用的 SIM 卡交叉测试。"
    if reason == "network_registration_denied":
        return "注册被拒绝", "保留拒绝码，换位置或换卡复测，请运营商核对卡状态、区域覆盖及设备绑定。"
    if reason == "network_registered_not_attached":
        return "已注册，数据未附着", "请运营商核对数据业务、流量及 APN，换可用卡交叉测试。"
    if reason == "network_not_attached":
        return "4G 未附着", "断电检查天线和供电，移到窗边再测。仍失败时用同一张卡换板对照。"
    if reason == "network_no_suitable_cells":
        return "当前区域无合适小区", "移至室外复测，记录拒绝码并请运营商核对覆盖和卡的区域限制。"
    if reason.startswith("clock_") or reason in ("time_budget_exhausted", "set_clock_failed"):
        return "未取得可信时间", "核对编译电脑日期、授时主备地址、HTTP Date 和运营商时钟。"
    if reason == "rf_enable_failed":
        return "射频恢复失败", "检查模组供电和天线，整板断电重启后查看 RF_RESTART。"
    return "模组初始化失败", "核对固件型号、模组供电、UART 接线和启动日志中的 AT 应答。"


def diagnose(text, repair=False):
    """Return exit code, conclusion and action for one wake cycle."""
    routes = re.findall(r"(?:NETWORK_SELECT|IMAGE_TRANSPORT): (4G|Wi-Fi)", text)
    route = routes[-1] if routes else ""
    if route == "Wi-Fi":
        return INCOMPLETE, "本轮使用 Wi-Fi，4G 未验证", "核对 main/device_local.h 中 CAMERA_WIFI_ENABLE=0 和板上固件版本。"
    if "CELLULAR_CHECK_BEGIN" in text:
        check = text.split("CELLULAR_CHECK_BEGIN")[-1]
        if ("CELLULAR_CHECK_PASS" in check and "NETWORK_SELECT: 4G" in check
                and "DATA_ATTACHED" in check and "CELLULAR_CHECK_FAILED" not in check):
            if re.search(r"UPLOAD_PROBE host=[\w.-]+ socket=1 result=ESP_OK", check):
                return PASS, "4G、授时和上传端口建连通过（未拍照，未验证收图）", ""
            return INCOMPLETE, "已附着且授时通过，未验证上传连接", "ML307 可用新版固件检测上传连接 1。"
        if "CELLULAR_CHECK_FAILED" not in check and not re.search(r"Brownout|Guru Meditation|panic'ed|abort\(", check):
            return INCOMPLETE, "4G 主动测试尚无最终结果", "延长监听时间并检查设备是否重启。"
    elif repair and text.strip():
        return INCOMPLETE, "设备未确认主动测试，可能已进入正常拍照流程", "请核对串口并使用支持菜单 5 的新版固件。"
    if ACCEPTED.search(text):
        if route == "4G" or "DATA_ATTACHED" in text or "modem_http: Uploading" in text:
            return PASS, "4G 上传已获服务器确认", ""
        return INCOMPLETE, "已收图，缺少 4G 路径证据", "从启动开始采集，确认 NETWORK_SELECT: 4G。"
    # Ignore failures already handled by a fresh modem start in this boot.
    current = text.rsplit("MODEM_POWER_CYCLE", 1)[-1]
    reasons = FAILURE.findall(current)
    if re.search(r"\+CME ERROR:\s*(?:SIM not inserted|10\b)", current, re.I) and "DATA_ATTACHED" not in current:
        reasons.append("sim_missing")
    if reasons:
        reason = reasons[-1]
        title, action = network_error(reason)
        if reason == "network_not_attached" and "SIM_IDENTITY readable=0" in current:
            action = "SIM 报就绪但未读出用户身份。完全断电后检查卡座接触，用已知可用的 SIM 或另一块板交叉测试。"
        elif (reason == "network_not_attached" and "no network service" in text
              and "SIM_IDENTITY readable=1" in text and "+CSQ: 99," in current):
            title = "SIM 身份可读，模组报告无网络服务，信号未知"
            action = "尚未进入 TCP 阶段。断电检查主天线、供电，同位置换已知可用卡或板交叉验证。"
            if "OPERATOR_SCAN_BEGIN" not in text:
                action += " 本轮未执行搜网，检查固件版本。"
        return FAIL, f"{title}（{reason}）", action
    if re.search(r"Brownout|Guru Meditation|panic'ed|abort\(\) was called", text):
        return FAIL, "设备异常重启", "检查供电与复位原因，保存崩溃日志和对应 ELF 文件。"
    if "Cannot load configuration" in text or "NVS unavailable" in text:
        return FAIL, "配置读取失败", "检查 NVS 和新版分区表。首次升级需完整烧录并包含 install.bin。"
    if "UPLOAD_PREFLIGHT_FAILED" in text:
        return FAIL, "拍照后链路恢复失败", "检查 UPLOAD_LINK、注册和 IP，本轮未发送图片。"
    if "Adaptive capture failed" in text or "Capture failed:" in text:
        return FAIL, "拍照失败", "检查摄像头供电和排线，确认能完成采集。"
    if "waiting for download" in text or "DOWNLOAD_BOOT" in text:
        return INCOMPLETE, "仍在下载模式", "松开 BOOT 后按一次 RST，检查能否进入应用。"
    if re.search(r"invalid header:|No bootable app partitions|invalid partition table", text, re.I):
        return FAIL, "启动镜像或分区异常", "检查烧录参数，按同一次构建的 build/flash_args 核对文件和偏移。"
    attempts = re.findall(r"Upload attempt failed: \w+, HTTP (\d+)", text)
    if attempts and (SLEEP.search(text) or len(attempts) >= 3):
        status = int(attempts[-1])
        if status:
            return FAIL, f"服务器未确认收图（HTTP {status}）", "核对实际上传路径、服务器日志、响应 code 和返回的设备 ID。"
        if "UPLOAD_TCP_FAILED" in text.rsplit("Uploading ", 1)[-1]:
            return FAIL, "上传 TCP 建连失败", "核对服务器地址和 80 端口，检查信号、IP 和模组断电重试后的附着状态。"
        if "Incomplete HTTP response" in text:
            return FAIL, "上传回包不完整", "按设备 ID 和时间检查服务器是否已收图，核对 HTTP 响应及超时。"
        if re.search(r"modem_http: Uploading|TCP send |Modem accepted |Sent \d+ bytes", text):
            return FAIL, "4G 发送中断", "检查天线和供电，换位置复测。核对固件是否支持部分发送续传和缓冲区等待。"
        return FAIL, "上传失败，未收到 HTTP 状态", "查看上传前的连接及请求构造日志，核对有效上传地址。"
    if not text.strip():
        return INCOMPLETE, "未收到串口日志", "检查端口和 USB 数据线。设备可能在深睡，先监听再按一次板上 RST。"
    if attempts:
        return INCOMPLETE, "已有失败尝试，尚未看到最终结果", "继续记录至收图确认或深睡，查看重试结果。"
    if "DATA_ATTACHED" in text:
        return INCOMPLETE, "已附着，缺少收图确认", "继续记录拍照、授时、上传及服务器回执。"
    return INCOMPLETE, "缺少完整的 4G 结果", "从开机记录至深睡，核对串口为 115200、启动模式和应用版本。"


def details(text):
    if "SHA-256 comparison failed" in text:
        yield "  启动校验告警　检查烧录工具的 Flash 参数和镜像是否来自同一次构建。"
    facts = []
    model = re.search(r"MODEM_DETECTED firmware=([\w.-]+)", text)
    if model:
        facts.append(model[1])
    if "MODEM_AT_READY" in text or "+CPIN: READY" in text:
        lost = re.search(r"(?:MODEM_AT_READY|\+CPIN: READY).*?(?:sim_missing|SIM not inserted|\+CME ERROR:\s*10\b)", text, re.S)
        facts.append("SIM 曾就绪后丢失" if lost else "SIM 就绪")
    identity = re.findall(r"SIM_IDENTITY readable=([01])", text)
    if identity:
        facts.append("SIM 身份" + ("可读" if identity[-1] == "1" else "未读出"))
    if "OPERATOR_SCAN_BEGIN" in text:
        survey = text.split("OPERATOR_SCAN_BEGIN")[-1]
        networks = re.findall(r'\(([0-3]),\s*"[^"]*",\s*"[^"]*",\s*"\d{5,6}"', survey)
        if networks:
            facts.append(f"搜到 {len(networks)} 个网络，其中 {networks.count('3')} 个标为禁止")
        else:
            facts.append("搜网未取得可解析的运营商列表")
    states = re.findall(r"REGISTRATION state=(\d+)|WAIT_REGISTRATION CEREG=\d+,(\d+)", text)
    changes = []
    for pair in states:
        status = "".join(pair)
        if not changes or changes[-1] != status:
            changes.append(status)
    if changes:
        facts.append("注册状态 " + " → ".join(changes))
    if "DATA_ATTACHED" in text:
        attached = re.search(r"\((\d+)\) modem_start: DATA_ATTACHED", text)
        facts.append(f"首次附着 {int(attached[1])/1000:.1f} 秒" if attached else "已附着")
    signal = re.findall(r"(?:CSQ=|\+CSQ:\s*)(\d+)", text)
    if signal:
        facts.append("CSQ " + ("99（未知）" if signal[-1] == "99" else signal[-1]))
    source = re.search(r"TIME_SYNC_OK (?:network=\S+ )?source=([\w.-]+)", text)
    if source:
        facts.append("授时 " + source[1])
    statuses = re.findall(r"HTTP status=(\d+)|Image upload accepted, HTTP (\d+)", text)
    if statuses:
        facts.append("HTTP " + "".join(statuses[-1]))
    if facts:
        yield "  过程　" + "，".join(facts)
    reject = re.findall(r"(?:REGISTRATION state=3|REGISTRATION_REJECT) type=(\d+) cause=(\d+)", text)
    if reject:
        yield "  拒绝码　type={} cause={}".format(*reject[-1])
    recovery = []
    for key, label in [("ATTACH_REQUEST", "主动附着"), ("RF_RESTART", "重启射频"),
                       ("AUTO_SELECTION", "自动选网"), ("MODEM_POWER_CYCLE", "模组断电重试"),
                       ("Upload attempt failed", "上传尝试失败")]:
        if key in text:
            recovery.append(f"{label} {text.count(key)} 次")
    if recovery:
        yield "  恢复与重试　" + "，".join(recovery)
    stages = re.findall(r"UPLOAD_RECOVERY stage=([123])\b", text)
    if stages:
        labels = {"1": "检查附着和 IP", "2": "复查链路，必要时重启射频", "3": "模组断电重注册"}
        yield "  上传恢复　" + " → ".join(labels[s] for s in stages)
    tcp_codes = re.findall(r"TCP open rejected: socket=1 code=(\d+)", text)
    if tcp_codes:
        yield "  上传连接错误码　" + "、".join(tcp_codes)
    codes = list(dict.fromkeys(re.findall(r"\+CME ERROR:\s*(\d+)", text)))
    if codes:
        yield "  模组返回　+CME ERROR " + "、".join(codes)
    if "HTTP_TIME_FAILED" in text:
        yield "  HTTP 授时失败过，请结合最终授时来源判断。"
    if "Modem accepted " in text or "TCP send buffer full" in text or "TCP send stalled" in text:
        yield "  发送时出现部分接收或缓冲区等待。"
    sent = re.findall(r"(?:Sent |TCP send (?:buffer full|stalled)[^\n]*? at )(\d+) bytes", text)
    if sent and not ACCEPTED.search(text):
        yield f"  单次上传已记录的最大进度（模组接收，非服务器确认）　{max(map(int, sent))} 字节"
    sleep = SLEEP.search(text)
    if sleep:
        yield f"  深睡　{sleep[1]} 秒（{int(sleep[1])/60:g} 分钟）"


def report(data, local_elf=None, repair=False):
    results = []
    for number, text in enumerate(cycles(clean(data)), 1):
        code, title, action = diagnose(text, repair)
        label = ("通过", "失败", "待确认")[code]
        print(f"\n第 {number} 轮 [{label}] {title}")
        app_version = re.search(r"App version:\s*([A-Za-z0-9._+-]+)", text)
        if app_version:
            print(f"  应用版本　{app_version[1]}")
        version = re.search(r"ELF file SHA256:\s*([a-fA-F0-9]{8,64})", text)
        if version:
            print(f"  板上固件　{version[1]}")
            if local_elf and not local_elf.startswith(version[1].lower()):
                print("  与本地 build/audioCamera.elf 不同，请核对烧录文件和目标板。")
        for line in details(text):
            print(line)
        if action:
            print("  建议　" + action)
        results.append(code)
    if not results:
        _, title, action = diagnose("")
        print(f"[待确认] {title}。{action}")
        return INCOMPLETE
    if len(results) > 1:
        print(f"\n通过 {results.count(PASS)} 轮，失败 {results.count(FAIL)} 轮，待确认 {results.count(INCOMPLETE)} 轮")
    if FAIL in results:
        return FAIL
    return results[-1]


def capture(uart, output, seconds, repair=False):
    deadline = time.monotonic() + seconds
    pending = b""
    hint_at = time.monotonic() + 15
    while time.monotonic() < deadline:
        chunk = uart.read(8192)
        if not chunk:
            if hint_at and time.monotonic() >= hint_at:
                print("15 秒内无输出。请确认串口，板子可能在深睡。按 Ctrl+C 可退出。", flush=True)
                hint_at = None
            continue
        hint_at = None
        output.write(chunk)
        output.flush()
        lines = (pending + chunk).split(b"\n")
        pending = lines.pop()
        for raw in lines:
            line = clean(raw)
            if repair and "CELLULAR_CHECK_READY" in line:
                uart.write(b"4G-CHECK\n")
                repair = False
            event = PROGRESS.search(line)
            if event:
                print("  " + event[0], flush=True)
            if SLEEP.search(line):
                return


def monitor(port, reset, seconds, repair=False):
    BUILD.mkdir(exist_ok=True)
    path = BUILD / datetime.now().strftime("4g-%Y%m%d-%H%M%S-%f.log")
    print(f"正在打开 {port}，115200。")
    if repair:
        print("复位后申请 4G 主动测试。确认 BEGIN 后本轮不拍照。旧固件或握手失败可能正常拍照上传。", flush=True)
    elif reset:
        print("将复位设备，固件会按现有配置拍照上传。", flush=True)
    with board_uart(port, reset or repair) as uart, path.open("xb") as output:
        print(f"日志保存在 {path}")
        if not reset and not repair:
            print("正在等待串口输出。深睡时可按 RST，设备会按现有配置拍照上传。")
        print("记录至深睡或超时，按 Ctrl+C 可提前分析。", flush=True)
        try:
            capture(uart, output, seconds, repair)
        except KeyboardInterrupt:
            print("\n已停止采集。")
    elf = BUILD / "audioCamera.elf"
    digest = hashlib.sha256(elf.read_bytes()).hexdigest() if elf.is_file() else None
    return report(path.read_bytes(), digest, repair)


def preview(port, seconds):
    BUILD.mkdir(exist_ok=True)
    path = BUILD / datetime.now().strftime("photo-%Y%m%d-%H%M%S-%f.jpg")
    print("仅适用于带 photo=1 的固件。复位后旧版或握手失败可能正常上传。", flush=True)
    deadline = time.monotonic() + seconds
    jpeg = bytearray()
    expected = 0
    pending = b""
    with board_uart(port, True) as uart:
        while time.monotonic() < deadline:
            lines = (pending + uart.read(8192)).split(b"\n")
            pending = lines.pop()
            for raw in lines:
                line = clean(raw)
                if "CELLULAR_CHECK_READY" in line:
                    if "photo=1" not in line:
                        uart.write(b"4G-CHECK\n")
                        print("旧固件没有本地拍摄功能，已请求进入网络自检。")
                        return INCOMPLETE
                    uart.write(b"4G-PHOTO\n")
                elif "camera_image:" in line:
                    print(line, flush=True)
                elif line.startswith("PHOTO_BEGIN "):
                    print(line, flush=True)
                    expected = int(re.search(r"bytes=(\d+)", line)[1])
                    jpeg.clear()
                elif line.startswith("JPEG:") and expected:
                    try:
                        jpeg.extend(base64.b64decode(line[5:], validate=True))
                    except ValueError:
                        print("串口照片数据损坏，未保存。请关闭其他串口程序后重试。")
                        return FAIL
                    if len(jpeg) > expected:
                        print("照片数据超过声明长度，未保存。")
                        return FAIL
                elif line == "PHOTO_END" and expected:
                    if len(jpeg) == expected and jpeg.startswith(b"\xff\xd8") and jpeg.endswith(b"\xff\xd9"):
                        path.write_bytes(jpeg)
                        print("本地照片已保存", path)
                        return PASS
                    print("JPEG 不完整，请检查串口后复测。")
                    return FAIL
                elif SLEEP.search(line):
                    print("设备已休眠，未收到完整照片。")
                    return FAIL
    print("未收到完整照片，检查串口和固件。")
    return INCOMPLETE


def menu():
    print("摄像头 4G 自检\n4  离线测试（不连接设备）"
          "\n5  主动恢复并检查上传端口（复位，旧版或握手失败可能正常拍照上传）"
          "\n6  串口取回本地照片（需新版固件，复位握手失败可能正常上传）")
    choice = input("输入序号 [4]：").strip() or "4"
    if choice == "4":
        return ["--test"]
    if choice not in ("5", "6"):
        raise ValueError("请输入 4、5 或 6。")
    from serial.tools.list_ports import comports
    ports = [p.device for p in comports()]
    print("检测到串口　" + ("、".join(ports) or "无"))
    default = ports[0] if len(ports) == 1 else "COM3"
    port = input(f"串口 [{default}]：").strip() or default
    return ["--port", port, "--repair" if choice == "5" else "--photo"]


def main():
    parser = argparse.ArgumentParser(description="摄像头 4G 串口诊断与独立测试")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--log", type=Path, help="分析已有日志")
    mode.add_argument("--test", action="store_true", help="运行本地模拟测试")
    mode.add_argument("--port", default="COM3", help="串口名，默认 COM3")
    action = parser.add_mutually_exclusive_group()
    action.add_argument("--photo", action="store_true", help="复位后本地取图，需 photo=1 固件")
    action.add_argument("--reset", action="store_true", help="复位设备，会触发拍照上传")
    action.add_argument("--repair", action="store_true", help="主动恢复并探测 4G，旧版可能正常拍照上传")
    parser.add_argument("--seconds", type=int, default=1200, help="最长监听秒数，默认 1200")
    args = parser.parse_args(menu() if sys.argv[1:] == ["--menu"] else None)
    if args.seconds <= 0 or ((args.reset or args.repair or args.photo) and (args.test or args.log)):
        parser.error("监听时间须为正数，复位只适用于串口监听。")
    if args.photo:
        return preview(args.port, args.seconds)
    if args.log:
        return report(args.log.read_bytes())
    if args.test:
        tests = ROOT / "tests" / "modem_host"
        check = subprocess.run([sys.executable, "-m", "unittest", "discover", "-s", str(tests),
                                "-p", "test_check_4g.py"], cwd=ROOT)
        if check.returncode:
            return FAIL
        print("日志诊断测试通过。继续运行固件 C 测试（需要 Windows MSVC）。", flush=True)
        result = subprocess.run([sys.executable, str(tests / "run_tests.py")], cwd=ROOT)
        if not result.returncode:
            result = subprocess.run([sys.executable, str(tests / "run_remote_tests.py")], cwd=ROOT)
        if result.returncode:
            print("固件回归未通过，请检查 MSVC 安装和上面的错误信息。")
            return FAIL
        print("离线回归全部通过。实机状态请用串口监听或日志分析确认。")
        return PASS
    return monitor(args.port, args.reset, args.seconds, args.repair)


if __name__ == "__main__":
    sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    try:
        sys.exit(main())
    except ImportError as exc:
        print(f"缺少串口依赖，请使用 check_4g.cmd 或 ESP-IDF Python。{exc}")
    except (OSError, ValueError) as exc:
        print(f"检查端口号、文件路径及是否有其他串口监视器占用。{exc}")
    sys.exit(ERROR)
