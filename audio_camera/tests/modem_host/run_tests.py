"""Build and execute production C parsers/coordinator with a fake UART (no device)."""
from pathlib import Path
import os
import shutil
import subprocess
import sys

TESTS = Path(__file__).resolve().parent
PROJECT = TESTS.parent.parent
OUTPUT = PROJECT / 'build' / 'modem_host_tests'
OUTPUT.mkdir(parents=True, exist_ok=True)

def run():
    sources = [PROJECT/'main/network/modem_at.c', PROJECT/'main/network/modem_clock.c']
    jobs = [('parsers', TESTS/'test_parsers.c'), ('workflow', TESTS/'test_modem.c'), ('http_time', TESTS/'test_http.c'), ('dial', TESTS/'test_dial.c'), ('cycle', TESTS/'test_cycle.c'), ('reply', TESTS/'test_reply.c')]
    if os.name == 'nt':
        vswhere = Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)'))/'Microsoft Visual Studio/Installer/vswhere.exe'
        root = subprocess.check_output([str(vswhere), '-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'], text=True).strip()
        if not root:
            raise RuntimeError('MSVC C compiler not found')
        vcvars = Path(root)/'VC/Auxiliary/Build/vcvars64.bat'
        # Windows assertion failures may have a negative NTSTATUS.
        check_exit = 'if not "%errorlevel%"=="0" exit /b 1'
        lines = ['@echo off', f'call "{vcvars}" >nul', check_exit]
        # The cycle test provides its SDK shims in one file. Keep the empty
        # platform headers confined to this test's build directory.
        sdk = OUTPUT / 'cycle_sdk'
        for header in ('driver/rtc_io.h','esp_sleep.h','esp_netif.h','nvs_flash.h','esp_camera.h',
                       'freertos/FreeRTOS.h','mbedtls/base64.h','esp_rom_uart.h'):
            path = sdk/header
            path.parent.mkdir(exist_ok=True, parents=True)
            path.write_text('#pragma once\n')
        for name, test in jobs:
            args = ['cl', '/nologo', '/utf-8', '/W3', '/std:c11', '/D_CRT_SECURE_NO_WARNINGS', f'/I{TESTS/"include"}', f'/I{PROJECT/"main"}', *[f'/I{PROJECT/"main"/sub}' for sub in ('imaging','network','protocol')], f'/FI{TESTS/"include/compat.h"}', *map(str, sources), str(test), f'/Fe:{name}.exe']
            if name == 'cycle':
                args[1:1] = [f'/I{sdk}', f'/I{PROJECT/"components/components/json/cJSON"}']
            lines += [subprocess.list2cmdline(args), check_exit, f'{name}.exe', check_exit]
        lines += ['exit /b 0']
        batch = OUTPUT/'run.cmd'
        batch.write_text('\n'.join(lines)+'\n', encoding='utf-8')
        command = ['cmd.exe', '/d', '/c', str(batch)]
        result = subprocess.run(command, cwd=OUTPUT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        try:
            output = result.stdout.decode('utf-8')
        except UnicodeDecodeError:
            output = result.stdout.decode('mbcs', errors='replace')
        output = output.replace('\r\r\n', '\n').replace('\r\n', '\n')
        (OUTPUT/'results.log').write_text(output, encoding='utf-8')
        print(output)
        markers = ('AT_AND_CLOCK_PARSERS_PASS', 'MODEM_WORKFLOW_PASS', 'HTTP_TRANSPORT_PASS', 'DIAL_PASS', 'CYCLE_PASS', 'REPLY_AUTH_PASS')
        return result.returncode or int(not all(marker in output for marker in markers))
    raise RuntimeError('This harness currently provides Windows/MSVC platform stubs.')

if __name__ == '__main__':
    sys.exit(run())
