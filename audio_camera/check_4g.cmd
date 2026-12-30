@echo off
setlocal
set "PYTHONUTF8=1"
set "cameraPython=C:\idf_audio_camera\tools\python_env\idf4.4_py3.8_env\Scripts\python.exe"
if not exist "%cameraPython%" set "cameraPython=python"
if "%~1"=="" goto menu
"%cameraPython%" "%~dp0check_4g.py" %*
exit /b %errorlevel%

:menu
"%cameraPython%" "%~dp0check_4g.py" --menu
set "result=%errorlevel%"
pause
exit /b %result%
