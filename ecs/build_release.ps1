param([string]$Python = 'python')
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
& $Python -B (Join-Path $projectRoot 'ecs\scripts\build_release.py')
if ($LASTEXITCODE -ne 0) { throw 'Release build failed' }
