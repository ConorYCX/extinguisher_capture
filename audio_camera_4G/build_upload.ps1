$ErrorActionPreference = 'Continue'
$env:IDF_PATH = 'C:/idf_audio_camera/esp-idf'
$env:IDF_TOOLS_PATH = 'C:/idf_audio_camera/tools'
$env:IDF_PYTHON_ENV_PATH = 'C:/idf_audio_camera/tools/python_env/idf4.4_py3.8_env'
$env:PYTHONIOENCODING = 'utf-8'
$env:CCACHE_DIR = Join-Path $PSScriptRoot 'build/.ccache'
$env:PATH = 'C:/idf_audio_camera/tools/python_env/idf4.4_py3.8_env/Scripts;C:/idf_audio_camera/tools/tools/cmake/3.23.1/bin;C:/idf_audio_camera/tools/tools/ninja/1.10.2;C:/idf_audio_camera/tools/tools/ccache/4.3/ccache-4.3-windows-64;C:/idf_audio_camera/tools/tools/xtensa-esp32s3-elf/esp-2021r2-patch5-8.4.0/xtensa-esp32s3-elf/bin;' + $env:PATH
& C:/idf_audio_camera/tools/tools/ninja/1.10.2/ninja.exe -C "$PSScriptRoot/build" -j 8 *> "$PSScriptRoot/build/upload-build.log"
$buildExit = $LASTEXITCODE
Get-Content "$PSScriptRoot/build/upload-build.log" -Tail 20
exit $buildExit
