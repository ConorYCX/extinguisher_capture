"""Run production remote_config.c against cJSON and transactional NVS stubs."""
from pathlib import Path
import os
import subprocess
import sys

sys.stdout.reconfigure(encoding='utf-8',errors='replace')

tests=Path(__file__).resolve().parent
project=tests.parent.parent
output=project/'build'/'remote_config_tests'
output.mkdir(parents=True,exist_ok=True)
vswhere=Path(os.environ.get('ProgramFiles(x86)','C:/Program Files (x86)'))/'Microsoft Visual Studio/Installer/vswhere.exe'
root=subprocess.check_output([str(vswhere),'-latest','-products','*','-requires','Microsoft.VisualStudio.Component.VC.Tools.x86.x64','-property','installationPath'],text=True).strip()
vcvars=Path(root)/'VC/Auxiliary/Build/vcvars64.bat'
cjson=project/'components/components/json/cJSON'
args=['cl','/nologo','/W3','/utf-8','/std:c11','/D_CRT_SECURE_NO_WARNINGS',f'/I{tests/"include"}',f'/I{project/"main"}', *[f'/I{project/"main"/sub}' for sub in ('imaging','network','protocol')],f'/I{cjson}',str(project/'main/protocol/remote_config.c'),str(project/'main/protocol/upload_response.c'),str(cjson/'cJSON.c'),str(tests/'test_remote_config.c'),'/Fe:remote_config.exe']
batch=output/'run.cmd'
batch.write_text('@echo off\ncall "'+str(vcvars)+'" >nul\nif errorlevel 1 exit /b %errorlevel%\n'+subprocess.list2cmdline(args)+'\nif errorlevel 1 exit /b %errorlevel%\nremote_config.exe\n',encoding='utf-8')
result=subprocess.run(['cmd.exe','/d','/c',str(batch)],cwd=output,stdout=subprocess.PIPE,stderr=subprocess.STDOUT)
log=result.stdout.decode('utf-8',errors='replace')
(output/'results.log').write_text(log,encoding='utf-8')
print(log)
markers = [line.split('puts("', 1)[1].split('"', 1)[0]
           for line in (tests/'test_remote_config.c').read_text(encoding='utf8').splitlines()
           if line.strip().startswith('puts("PASS ')]
if result.returncode or not markers or not all(marker in log.splitlines() for marker in markers):
    raise SystemExit(result.returncode or 'Remote tests missing PASS markers')
