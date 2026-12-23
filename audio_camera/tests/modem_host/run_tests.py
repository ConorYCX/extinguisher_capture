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
    sources = [PROJECT/'main/modem_at.c', PROJECT/'main/modem_clock.c']
    jobs = [('parsers', TESTS/'test_parsers.c'), ('workflow', TESTS/'test_modem.c'), ('http_time', TESTS/'test_http.c')]
    if os.name == 'nt':
        vswhere = Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)'))/'Microsoft Visual Studio/Installer/vswhere.exe'
        root = subprocess.check_output([str(vswhere), '-latest', '-products', '*', '-requires', 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64', '-property', 'installationPath'], text=True).strip()
        if not root:
            raise RuntimeError('MSVC C compiler not found')
        vcvars = Path(root)/'VC/Auxiliary/Build/vcvars64.bat'
        lines = ['@echo off', f'call "{vcvars}" >nul', 'if errorlevel 1 exit /b %errorlevel%']
        for name, test in jobs:
            args = ['cl', '/nologo', '/W3', '/std:c11', '/D_CRT_SECURE_NO_WARNINGS', f'/I{TESTS/"include"}', f'/I{PROJECT/"main"}', f'/FI{TESTS/"include/compat.h"}', *map(str, sources), str(test), f'/Fe:{name}.exe']
            lines += [subprocess.list2cmdline(args), 'if errorlevel 1 exit /b %errorlevel%', f'{name}.exe', 'if errorlevel 1 exit /b %errorlevel%']
        lines += ['exit /b 0']
        batch = OUTPUT/'run.cmd'
        batch.write_text('\n'.join(lines)+'\n', encoding='utf-8')
        command = ['cmd.exe', '/d', '/c', str(batch)]
        result = subprocess.run(command, cwd=OUTPUT, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        output = result.stdout.decode('mbcs', errors='replace')
        (OUTPUT/'results.log').write_text(output, encoding='utf-8')
        print(output)
        return result.returncode
    raise RuntimeError('This harness currently provides Windows/MSVC platform stubs.')

if __name__ == '__main__':
    sys.exit(run())
