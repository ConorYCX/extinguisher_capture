"""Sanitized UART sequences from the camera. No serial port or network access."""
from contextlib import redirect_stdout
from io import BytesIO, StringIO
import unittest
from tempfile import TemporaryDirectory
from pathlib import Path
from unittest.mock import Mock, patch

import check_4g as check


START = "camera_network: NETWORK_SELECT: 4G\nmodem_start: MODEM_AT_READY\n"
ATTACHED = START + "modem_start: DATA_ATTACHED\n"
UPLOADING = ATTACHED + "modem_http: Uploading 219156 bytes to http://example.test/upload\n"
RECEIPT = "upload: HTTP status=200\nupload: UPLOAD_CONFIRMED: server accepted the image\n"
RETRY = "demo: Upload attempt failed: ESP_FAIL, HTTP 0\n"
SLEEP = "demo: Deep sleep for 60 seconds\n"


class Check4G(unittest.TestCase):
    def test_release_and_build_identity(self):
        text = "App version: v5.0\nELF file SHA256: 1234567890abcdef...\n"+START+UPLOADING+RECEIPT+SLEEP
        with redirect_stdout(StringIO()) as out:
            check.report(text.encode(), "1234567890abcdef"*4)
        self.assertIn("v5.0",out.getvalue())
        self.assertNotIn("与本地",out.getvalue())
        with redirect_stdout(StringIO()) as out:
            check.report(text.encode(), "a"*64)
        self.assertIn("与本地",out.getvalue())

    def test_buffer_progress_includes_partial_acceptance(self):
        text = UPLOADING + "Sent 81920 bytes\nTCP send buffer full at 96880 bytes\n" + RETRY + SLEEP
        output = self.replay(text, check.FAIL)
        self.assertIn("96880",output)

    def test_cycle_failures(self):
        for log, title in [("Cannot load configuration: ESP_ERR_INVALID_STATE", "配置读取失败"),
                           ("UPLOAD_PREFLIGHT_FAILED stage=3", "拍照后链路恢复失败"),
                           ("Capture failed: ESP_FAIL", "拍照失败")]:
            self.assertEqual(check.diagnose(ATTACHED + log + "\n" + SLEEP)[:2], (check.FAIL, title))

    def test_preview_requires_complete_jpeg(self):
        for length, expected in [(4, check.PASS), (9, check.FAIL)]:
            with TemporaryDirectory() as tmp, patch.object(check, "BUILD", Path(tmp)), \
                    patch.object(check, "board_uart") as port, redirect_stdout(StringIO()):
                uart = port.return_value.__enter__.return_value
                uart.read.side_effect = [b"CELLULAR_CHECK_RE", b"ADY photo=1\r\n",
                    f"PHOTO_BEGIN bytes={length} capture_ms=1200\n".encode(),
                    b"JPEG:/9j/2Q==\r\nPHOTO_END\n"]
                self.assertEqual(check.preview("COM3", 2), expected)
                uart.write.assert_called_once_with(b"4G-PHOTO\n")
                self.assertEqual(len(list(Path(tmp).glob("*.jpg"))), int(expected==check.PASS))

    def test_idle_no_service_is_before_tcp(self):
        text = START + "SIM_IDENTITY readable=1\n+CME ERROR: no network service\n+CSQ: 99,99\n"
        output = self.replay(text + "NETWORK_FAILED reason=network_not_attached\n", check.FAIL)
        self.assertIn("尚未进入 TCP", output)
        self.assertIn("未执行搜网", output)

    def test_maintenance_distinguishes_time_from_tcp(self):
        text = "CELLULAR_CHECK_BEGIN\n" + ATTACHED + "TIME_SYNC_OK\n"
        self.assertIn("未验证上传连接", self.replay(text + "CELLULAR_CHECK_PASS", check.INCOMPLETE))
        text += "UPLOAD_PROBE host=example.test socket=1 result=ESP_OK\n"
        self.assertIn("未验证收图", self.replay(text + "CELLULAR_CHECK_PASS", check.PASS))
        self.assertIn("上传端口建连失败", self.replay(text + "CELLULAR_CHECK_FAILED reason=probe_upload_failed", check.FAIL))

    def test_recovery_stages_do_not_replace_receipt(self):
        text = ATTACHED + "UPLOAD_RECOVERY stage=1\nUPLOAD_RECOVERY stage=2\n"
        text += "TCP open rejected: socket=1 code=559\nUPLOAD_RECOVERY stage=3\n"
        text += "UPLOAD_RETRY stage=3 same_image=1\n"
        self.replay(text, check.INCOMPLETE)
        output = self.replay(text + RECEIPT + SLEEP, check.PASS)
        self.assertIn("模组断电重注册", output)
        self.assertIn("559", output)

    def test_repair_handshake_and_new_attempt(self):
        data = ("CELLULAR_CHECK_READY\nCELLULAR_CHECK_BEGIN\n" + START +
                "SIM_NOT_READY reason=sim_missing\nMODEM_POWER_CYCLE reason=sim_missing\n"
                "MODEM_AT_READY\nDATA_ATTACHED\nUPLOAD_PROBE host=example.test socket=1 result=ESP_OK\n"
                "CELLULAR_CHECK_PASS host=example.test\n" + SLEEP).encode()
        uart, raw = Mock(), BytesIO()
        uart.read.side_effect = [data[i:i+3] for i in range(0, len(data), 3)]
        with redirect_stdout(StringIO()):
            check.capture(uart, raw, 5, repair=True)
            self.assertEqual(check.report(raw.getvalue(), repair=True), check.PASS)
        uart.write.assert_called_once_with(b"4G-CHECK\n")

    def test_no_maintenance_ack_or_attachment(self):
        for text in (ATTACHED + RECEIPT, START + "CELLULAR_CHECK_BEGIN\nCELLULAR_CHECK_PASS\n"):
            self.assertEqual(check.diagnose(text, repair=True)[0], check.INCOMPLETE)

    def test_sim_disappears_with_signal_on_old_firmware(self):
        text = START + "+CPIN: READY\n+CME ERROR: SIM not inserted\n+CSQ: 16,99\n"
        output = self.replay(text + "NETWORK_FAILED reason=network_not_attached\n" + SLEEP, check.FAIL)
        self.assertIn("sim_missing", output)
        self.assertIn("曾就绪后丢失", output)

    def test_http_probe_failure_after_recovery(self):
        text = "CELLULAR_CHECK_BEGIN\n" + START + "NETWORK_FAILED reason=network_not_attached\n"
        text += "MODEM_POWER_CYCLE reason=network_not_attached\nDATA_ATTACHED\n"
        text += "CELLULAR_CHECK_FAILED reason=probe_http_failed\n" + SLEEP
        self.assertIn("主服务器 HTTP 探测失败", self.replay(text, check.FAIL))

    def test_scan_is_evidence_only(self):
        text = "CELLULAR_CHECK_BEGIN\n" + START + "SIM_IDENTITY readable=0\nOPERATOR_SCAN_BEGIN\n"
        text += '+COPS: (1,"A","A","00101",7),(3,"B","B","00102",7)\n'
        text += "CELLULAR_CHECK_FAILED reason=network_not_attached\n"
        output = self.replay(text + SLEEP, check.FAIL)
        self.assertIn("搜到 2 个网络，其中 1 个标为禁止", output)
        self.assertIn("未读出用户身份", output)

    def test_missing_sim_retry_uses_latest_outcome(self):
        text = START + "SIM_NOT_READY reason=sim_missing\nMODEM_POWER_CYCLE reason=sim_missing\n"
        text += "MODEM_AT_READY\nNETWORK_FAILED reason=network_registered_not_attached\n"
        self.assertIn("已注册，数据未附着", self.replay(text + SLEEP, check.FAIL))

    def replay(self, text, expected):
        output = StringIO()
        with redirect_stdout(output):
            result = check.report(text.encode("utf-8"))
        self.assertEqual(result, expected, output.getvalue())
        return output.getvalue()

    def test_temporary_idle_and_sd_error_do_not_fail_upload(self):
        text = START + "REGISTRATION state=0\nREGISTRATION state=1\nDATA_ATTACHED\n"
        text += "Camera SD Card Failed\nTIME_SYNC_OK source=example.test\n" + RECEIPT + SLEEP
        output = self.replay(text, check.PASS)
        self.assertIn("0 → 1", output)
        self.assertIn("HTTP 200", output)

    def test_stuck_idle_with_signal(self):
        text = START + "WAIT_REGISTRATION CEREG=3,0 state=not_registered_not_searching\n"
        text += "+CSQ: 14,99\n+CGATT: 0\nATTACH_REQUEST result=ESP_OK\n"
        text += "RF_RESTART off=ESP_OK on=ESP_OK\nAUTO_SELECTION result=ESP_OK\n"
        text += "NETWORK_FAILED reason=network_not_attached\n" + SLEEP
        output = self.replay(text, check.FAIL)
        for evidence in ("未附着", "CSQ 14", "主动附着", "重启射频", "自动选网"):
            self.assertIn(evidence, output)

    def test_distinct_failure_actions(self):
        for reason, advice in [
            ("at_not_ready", "UART"), ("sim_missing", "接触"), ("sim_pin_required", "PIN"),
            ("sim_not_ready_or_at_timeout", "不能证明缺卡"),
            ("sim_puk_required", "PUK"), ("rf_enable_failed", "射频"),
            ("network_registered_not_attached", "APN"), ("network_no_suitable_cells", "覆盖"),
            ("clock_not_advancing_or_inconsistent", "授时"),
        ]:
            with self.subTest(reason=reason):
                output = self.replay(START + "No network available: ESP_FAIL reason=" + reason, check.FAIL)
                self.assertIn(advice, output)

    def test_reject_then_idle_preserves_cause(self):
        text = START + "REGISTRATION state=3 type=0 cause=7\nREGISTRATION state=0\n"
        text += "NETWORK_FAILED reason=network_registration_denied\n"
        self.assertIn("type=0 cause=7", self.replay(text, check.FAIL))

    def test_http_time_out_then_operator_clock_and_552(self):
        text = ATTACHED + "HTTP_TIME_FAILED host=example.test phase=tcp_open\n"
        text += "TIME_SYNC_OK source=operator-CCLK-advancing\n"
        text += ("UPLOAD_TCP_FAILED host=example.test reply=\r\n+CME ERROR: 552\n" + RETRY) * 3
        output = self.replay(text + SLEEP, check.FAIL)
        for evidence in ("TCP 建连失败", "552", "operator-CCLK-advancing", "3 次"):
            self.assertIn(evidence, output)

    def test_send_interrupted_at_64k(self):
        text = UPLOADING + "Sent 65536 bytes\nModem accepted 168/256 bytes\n" + RETRY
        text += "+CME ERROR: 550\n" + RETRY + SLEEP
        output = self.replay(text, check.FAIL)
        for evidence in ("发送中断", "550", "65536", "部分接收"):
            self.assertIn(evidence, output)

    def test_retry_succeeds_in_same_cycle(self):
        text = UPLOADING + "TCP send buffer full at 16384 bytes\n" + RETRY + RECEIPT + SLEEP
        self.assertIn("上传尝试失败 1 次", self.replay(text, check.PASS))

    def test_200_needs_application_confirmation(self):
        text = UPLOADING + "HTTP status=200 response_bytes=22 body=private_response\n"
        self.replay(text, check.INCOMPLETE)
        output = self.replay(text + "Upload attempt failed: ESP_OK, HTTP 200\n" + SLEEP, check.FAIL)
        self.assertIn("服务器未确认", output)
        self.assertNotIn("private_response", output)

    def test_wrong_transport_and_missing_evidence(self):
        for text in ("", "Wi-Fi HTTP\n" + RECEIPT, "NETWORK_SELECT: Wi-Fi\n" + RECEIPT,
                     ATTACHED, UPLOADING + RETRY):
            self.replay(text, check.INCOMPLETE)

    def test_later_cycle_does_not_hide_failure(self):
        text = ATTACHED + "TIME_SYNC_FAILED reason=clock_stale_or_inconsistent\n" + SLEEP
        output = self.replay(text + "ESP-ROM:esp32s3\n" + ATTACHED + RECEIPT + SLEEP, check.FAIL)
        self.assertIn("通过 1 轮，失败 1 轮", output)

    def test_reset_cannot_inherit_previous_receipt(self):
        text = ATTACHED + RECEIPT + "ESP-ROM:esp32s3\n" + START
        self.assertIn("待确认 1 轮", self.replay(text, check.INCOMPLETE))

    def test_serial_fragments_and_firmware_mismatch(self):
        data = b"\x00\xff\x1b[0;32mELF file SHA256: 12345678...\x1b[0m\r\n"
        data += (ATTACHED + RECEIPT + SLEEP).replace("\n", "\r\n").encode()
        uart = Mock()
        uart.read.side_effect = [data[i:i+3] for i in range(0, len(data), 3)]
        raw, output = BytesIO(), StringIO()
        with redirect_stdout(output):
            check.capture(uart, raw, 5)
            self.assertEqual(check.report(raw.getvalue(), "abcdef1234"), check.PASS)
        self.assertEqual(raw.getvalue(), data)
        self.assertIn("与本地 build/audioCamera.elf 不同", output.getvalue())
        uart.write.assert_not_called()

    def test_boot_problem_is_separate_from_network_result(self):
        self.assertIn("下载模式", self.replay("waiting for download", check.INCOMPLETE))
        self.assertIn("启动镜像", self.replay("invalid header: 0xffffffff", check.FAIL))
        text = "ESP-ROM:esp32s3\nSHA-256 comparison failed:\ncpu_start: Project name: audioCamera\n"
        self.assertIn("启动校验告警", self.replay(text + ATTACHED + RECEIPT, check.PASS))

    def test_reset_is_explicit_and_uart_closes_on_error(self):
        with patch.dict("sys.modules", {"serial": Mock()}) as modules, patch("device_monitor.time.sleep") as delay:
            uart = modules["serial"].Serial.return_value
            delay.side_effect = lambda _: self.assertTrue(uart.rts)
            with self.assertRaises(OSError):
                with check.board_uart("COM3", reset=True):
                    self.assertFalse(uart.rts)
                    raise OSError("detached")
            delay.assert_called_once()
            uart.close.assert_called_once()

    def test_default_monitor_never_pulses_reset(self):
        with patch.dict("sys.modules", {"serial": Mock()}) as modules:
            uart = modules["serial"].Serial.return_value
            with check.board_uart("COM7"):
                self.assertEqual(uart.port, "COM7")
                self.assertEqual(uart.baudrate, 115200)
                self.assertFalse(uart.dtr)
                self.assertFalse(uart.rts)
            uart.close.assert_called_once()
