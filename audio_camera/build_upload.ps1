$ErrorActionPreference = 'Stop'
$localHeader = Join-Path $PSScriptRoot 'main/device_local.h'
if (!(Test-Path -LiteralPath $localHeader) -or (Select-String -LiteralPath $localHeader -SimpleMatch 'example.invalid' -Quiet)) {
    throw 'Copy main/device_local.example.h to main/device_local.h and configure your upload URL first.'
}
$env:IDF_PATH = 'C:/idf_audio_camera/esp-idf'
$env:IDF_TOOLS_PATH = 'C:/idf_audio_camera/tools'
$env:IDF_PYTHON_ENV_PATH = 'C:/idf_audio_camera/tools/python_env/idf4.4_py3.8_env'
$env:PYTHONIOENCODING = 'utf-8'
$env:CCACHE_DIR = Join-Path $PSScriptRoot 'build/.ccache'
$env:PATH = 'C:/idf_audio_camera/tools/python_env/idf4.4_py3.8_env/Scripts;C:/idf_audio_camera/tools/tools/cmake/3.23.1/bin;C:/idf_audio_camera/tools/tools/ninja/1.10.2;C:/idf_audio_camera/tools/tools/ccache/4.3/ccache-4.3-windows-64;C:/idf_audio_camera/tools/tools/xtensa-esp32s3-elf/esp-2021r2-patch5-8.4.0/xtensa-esp32s3-elf/bin;' + $env:PATH
$cameraBuildDir = Join-Path $PSScriptRoot 'build'
New-Item -ItemType Directory -Force $cameraBuildDir | Out-Null
# This folder is a new checkout; never reuse absolute paths from a copied cache.
if (!(Test-Path -LiteralPath (Join-Path $cameraBuildDir 'build.ninja'))) {
    # Windows PowerShell 5 treats native stderr as an error; trust process exit codes.
    $ErrorActionPreference = 'Continue'
    & C:/idf_audio_camera/tools/tools/cmake/3.23.1/bin/cmake.exe -S $PSScriptRoot -B $cameraBuildDir -G Ninja -D IDF_TARGET=esp32s3 *> (Join-Path $cameraBuildDir 'configure.log')
    $configureExit = $LASTEXITCODE
    $ErrorActionPreference = 'Stop'
    if ($configureExit -ne 0) {
        Get-Content (Join-Path $cameraBuildDir 'configure.log') -Tail 30
        exit $configureExit
    }
}
$ErrorActionPreference = 'Continue'
& C:/idf_audio_camera/tools/tools/ninja/1.10.2/ninja.exe -C "$PSScriptRoot/build" -j 8 *> "$PSScriptRoot/build/upload-build.log"
$buildExit = $LASTEXITCODE
$ErrorActionPreference = 'Stop'
Get-Content "$PSScriptRoot/build/upload-build.log" -Tail 20
exit $buildExit
