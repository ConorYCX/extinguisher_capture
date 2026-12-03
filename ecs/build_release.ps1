$ErrorActionPreference = 'Stop'

$deployRoot = Split-Path -Parent $MyInvocation.MyCommand.Path

# ecs is the full release directory; this script only regenerates the manifest and the archive.
$requiredFiles = @(
    'web\audio_camera2.php',
    'web\classify_batch.php',
    'web\get_pending_images.php',
    'web\migrate_db.php',
    'web\view_data2.php',
    'web\recognition_details.php',
    'worker\php\detect.py',
    'worker\vision\reader.py',
    'worker\vision\recognize.py',
    'worker\vision\configs\gauge_models.yaml',
    'worker\vision\models\best.pt',
    'worker\vision\models\needle_best.pt',
    'worker\vision\background.py',
    'worker\vision\visualize.py'
)
foreach ($file in $requiredFiles) {
    if (-not (Test-Path -LiteralPath (Join-Path $deployRoot $file) -PathType Leaf)) {
        throw "Required release file is missing: $file"
    }
}

$releaseFiles = Get-ChildItem -LiteralPath $deployRoot -File -Recurse |
    Where-Object {
        $_.Name -ne 'manifest.sha256' -and
        $_.Extension -ne '.pyc' -and
        $_.FullName -notmatch '[\\/]__pycache__[\\/]'
    }
$manifest = foreach ($file in $releaseFiles) {
    $relative = $file.FullName.Substring($deployRoot.Length + 1).Replace('\', '/')
    $hash = (Get-FileHash -Algorithm SHA256 -LiteralPath $file.FullName).Hash.ToLowerInvariant()
    "$hash  $relative"
}
[System.IO.File]::WriteAllText(
    (Join-Path $deployRoot 'manifest.sha256'),
    (($manifest | Sort-Object) -join "`n") + "`n",
    [System.Text.Encoding]::ASCII
)

$version = (Get-Content -Raw -LiteralPath (Join-Path $deployRoot 'VERSION')).Trim()
$archive = Join-Path (Split-Path -Parent $deployRoot) "firecode-ecs-$version.tar.gz"
Push-Location $deployRoot
try {
    $archiveEntries = @('manifest.sha256') + @(
        $releaseFiles | ForEach-Object {
            $_.FullName.Substring($deployRoot.Length + 1).Replace('\', '/')
        }
    )
    tar -czf $archive @archiveEntries
} finally {
    Pop-Location
}
if ($LASTEXITCODE -ne 0) {
    throw "Failed to create $archive"
}
$archiveHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash.ToLowerInvariant()
[System.IO.File]::WriteAllText(
    "$archive.sha256", "$archiveHash  $(Split-Path -Leaf $archive)`n", [System.Text.Encoding]::ASCII
)

Write-Host "ECS release refreshed at $deployRoot"
Write-Host "Archive: $archive"
