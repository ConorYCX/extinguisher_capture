param(
    [string]$Port = 'COM3',
    [int]$Baud = 460800
)

$ErrorActionPreference = 'Stop'
$flashPython = 'C:/idf_audio_camera/tools/python_env/idf4.4_py3.8_env/Scripts/python.exe'
$flashTool = 'C:/idf_audio_camera/esp-idf/components/esptool_py/esptool/esptool.py'
$flashBuild = Join-Path $PSScriptRoot 'build'
$flashManifest = Join-Path $flashBuild 'flash_args'
if (!(Test-Path -LiteralPath $flashManifest)) {
    throw 'Build first with ./build_upload.ps1; build/flash_args is missing.'
}

# Use the generated offsets, mode and frequency together. Never override the
# compiled Flash frequency with an old manually copied write_flash command.
Push-Location -LiteralPath $flashBuild
try {
    & $flashPython $flashTool --chip esp32s3 --port $Port --baud $Baud write_flash '@flash_args'
    $flashExit = $LASTEXITCODE
    if ($flashExit -ne 0) { throw "Firmware flash failed (exit $flashExit)." }
} finally {
    Pop-Location
}
