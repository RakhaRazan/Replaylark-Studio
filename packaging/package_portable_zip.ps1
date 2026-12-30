# Replaylark v1.2.0 - Portable ZIP Packager & Isolated Cleanroom Validator
# Compatible with Windows PowerShell 5.1+ (ASCII-safe)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..')).Path
Set-Location $RepoRoot

$Version = 'v1.2.0'
$ReleaseDir = Join-Path $RepoRoot 'release'
$StagingParent = Join-Path $ReleaseDir 'staging'
$StagingRoot = Join-Path $StagingParent 'Replaylark'
$ZipName = "Replaylark-$Version-Windows-x64-Portable.zip"
$ZipPath = Join-Path $ReleaseDir $ZipName
$ShaPath = Join-Path $ReleaseDir 'SHA256SUMS.txt'
$CleanroomDir = Join-Path $env:TEMP 'Replaylark_Cleanroom_Verify'

Write-Host '========================================================================'
Write-Host "Replaylark $Version - Portable ZIP Packager & Cleanroom Verification"
Write-Host '========================================================================'

function Assert-PathExists {
    param([string]$Path, [string]$Label)
    if (-not (Test-Path $Path)) {
        throw "Required $Label missing: $Path"
    }
}

# 1. Verify required built inputs exist
Assert-PathExists (Join-Path $RepoRoot 'Replaylark.exe') 'launcher binary'
Assert-PathExists (Join-Path $RepoRoot 'runtime\ReplaylarkCore.exe') 'core binary'
Assert-PathExists (Join-Path $RepoRoot 'README.md') 'README.md'
Assert-PathExists (Join-Path $RepoRoot 'LICENSE') 'LICENSE'
Assert-PathExists (Join-Path $RepoRoot 'THIRD_PARTY_NOTICES.txt') 'THIRD_PARTY_NOTICES.txt'
Assert-PathExists (Join-Path $RepoRoot 'models\README.txt') 'models/README.txt'

# 2. Clean and create spotless staging directory
Write-Host '[1/5] Staging spotless portable tree at release/staging/Replaylark/...'
if (Test-Path $StagingParent) {
    Remove-Item -Path $StagingParent -Recurse -Force
}
if (-not (Test-Path $ReleaseDir)) {
    New-Item -ItemType Directory -Path $ReleaseDir -Force | Out-Null
}
New-Item -ItemType Directory -Path $StagingRoot -Force | Out-Null

# Root files
Copy-Item -Path (Join-Path $RepoRoot 'Replaylark.exe') -Destination $StagingRoot -Force
Copy-Item -Path (Join-Path $RepoRoot 'README.md') -Destination $StagingRoot -Force
Copy-Item -Path (Join-Path $RepoRoot 'LICENSE') -Destination $StagingRoot -Force
Copy-Item -Path (Join-Path $RepoRoot 'THIRD_PARTY_NOTICES.txt') -Destination $StagingRoot -Force

# runtime/ (ReplaylarkCore.exe + verified DLLs only)
$StagedRuntime = Join-Path $StagingRoot 'runtime'
New-Item -ItemType Directory -Path $StagedRuntime -Force | Out-Null
Copy-Item -Path (Join-Path $RepoRoot 'runtime\ReplaylarkCore.exe') -Destination $StagedRuntime -Force
Get-ChildItem -Path (Join-Path $RepoRoot 'runtime') -Filter '*.dll' -File | ForEach-Object {
    if ($_.Name -match '(?i)(x264|x265|cudart|cudnn|cublas|gtest|gmock|pkgconf|brotlienc)') {
        throw "Disallowed DLL detected in runtime/: $($_.Name)"
    }
    if ($_.Name -match '(?i)d\.dll$' -and $_.Name -notmatch '(?i)^dav1d\.dll$') {
        throw "Debug DLL detected in runtime/: $($_.Name)"
    }
    Copy-Item -Path $_.FullName -Destination $StagedRuntime -Force
}

# assets/ (runtime assets only; exclude app.rc build resource script)
$StagedAssets = Join-Path $StagingRoot 'assets'
New-Item -ItemType Directory -Path $StagedAssets -Force | Out-Null
foreach ($assetFile in @('app.ico', 'logo-icon.svg', 'logo-mark-dark.svg', 'logo-mark-light.svg')) {
    $srcAsset = Join-Path $RepoRoot "assets\$assetFile"
    Assert-PathExists $srcAsset "asset $assetFile"
    Copy-Item -Path $srcAsset -Destination $StagedAssets -Force
}
foreach ($assetSub in @('demo', 'fonts', 'icons', 'locales', 'shaders', 'templates')) {
    $srcSub = Join-Path $RepoRoot "assets\$assetSub"
    Assert-PathExists $srcSub "assets/$assetSub"
    Copy-Item -Path $srcSub -Destination $StagedAssets -Recurse -Force
}

# Verify all 13 locale JSON files are staged
$LocaleCount = @(Get-ChildItem -Path (Join-Path $StagedAssets 'locales') -Filter '*.json' -File).Count
if ($LocaleCount -lt 13) {
    throw "Expected 13 locale JSON files in assets/locales/, found $LocaleCount"
}

# models/ (README.txt only - ZERO .onnx weights bundled)
$StagedModels = Join-Path $StagingRoot 'models'
New-Item -ItemType Directory -Path $StagedModels -Force | Out-Null
Copy-Item -Path (Join-Path $RepoRoot 'models\README.txt') -Destination $StagedModels -Force

# Verify zero forbidden directories, user settings, or .onnx weights exist in staging
foreach ($forbiddenDir in @('data', 'logs', 'cache', 'samples', '.git', 'src', 'build', 'tests')) {
    if (Test-Path (Join-Path $StagingRoot $forbiddenDir)) {
        throw "Forbidden directory found in staging tree: $forbiddenDir"
    }
}
$StagedSettings = @(Get-ChildItem -Path $StagingRoot -Filter 'settings.json' -Recurse -File -ErrorAction SilentlyContinue)
if ($StagedSettings.Count -gt 0) {
    throw "Forbidden user settings.json found in staging tree"
}
$StagedDb = @(Get-ChildItem -Path $StagingRoot -Filter '*.db*' -Recurse -File -ErrorAction SilentlyContinue)
if ($StagedDb.Count -gt 0) {
    throw "Forbidden database file found in staging tree"
}
$StagedEnLocale = Join-Path $StagedAssets 'locales\en.json'
Assert-PathExists $StagedEnLocale 'assets/locales/en.json'
try {
    $null = Get-Content -Path $StagedEnLocale -Raw -Encoding UTF8 | ConvertFrom-Json
} catch {
    throw "Invalid JSON in assets/locales/en.json: $($_.Exception.Message)"
}
$StagedOnnx = @(Get-ChildItem -Path $StagingRoot -Filter '*.onnx' -Recurse -File -ErrorAction SilentlyContinue)
if ($StagedOnnx.Count -gt 0) {
    throw "Unexpected .onnx model weights found in staging tree"
}

# 3. Compress to portable ZIP and generate SHA256SUMS.txt
Write-Host "[2/5] Compressing $ZipName (Optimal)..."
if (Test-Path $ZipPath) {
    Remove-Item -Path $ZipPath -Force
}

Add-Type -AssemblyName System.IO.Compression.FileSystem
[System.IO.Compression.ZipFile]::CreateFromDirectory(
    $StagingRoot,
    $ZipPath,
    [System.IO.Compression.CompressionLevel]::Optimal,
    $true
)

$HashObj = Get-FileHash -Path $ZipPath -Algorithm SHA256
$ShaLine = "$($HashObj.Hash.ToLower())  $ZipName"
Set-Content -Path $ShaPath -Value $ShaLine -Encoding ASCII

# 4. Print inventory & DLL audit report
Write-Host '[3/5] Generating inventory & DLL audit report...'
$AllStagedFiles = @(Get-ChildItem -Path $StagingRoot -Recurse -File)
$StagedBytes = ($AllStagedFiles | Measure-Object -Property Length -Sum).Sum
$StagedMb = [Math]::Round($StagedBytes / 1MB, 2)
$ZipBytes = (Get-Item $ZipPath).Length
$ZipMb = [Math]::Round($ZipBytes / 1MB, 2)
$StagedDlls = @(Get-ChildItem -Path $StagedRuntime -Filter '*.dll' -File | Sort-Object Name)

Write-Host '------------------------------------------------------------------------'
Write-Host "Inventory Report ($ZipName)"
Write-Host '------------------------------------------------------------------------'
Write-Host "Total staged files : $($AllStagedFiles.Count)"
Write-Host "Locale JSON files  : $LocaleCount"
Write-Host "Runtime DLL count  : $($StagedDlls.Count) (0 GPL x264/x265, 0 CUDA)"
Write-Host "Extracted size     : $StagedMb MB"
Write-Host "Compressed ZIP size: $ZipMb MB"
Write-Host "SHA-256            : $($HashObj.Hash.ToLower())"
Write-Host 'DLL Audit List:'
$DllNames = ($StagedDlls | ForEach-Object { $_.Name }) -join ', '
Write-Host "  $DllNames"
Write-Host '------------------------------------------------------------------------'

# 5. Automated Cleanroom Extract-and-Run Gate
Write-Host "[4/5] Running Isolated Cleanroom Gate in $CleanroomDir..."
if (Test-Path $CleanroomDir) {
    cmd /c "icacls `"$CleanroomDir`" /remove:d `"$env:USERNAME`" /T /C > nul 2>&1"
    Remove-Item -Path $CleanroomDir -Recurse -Force
}
New-Item -ItemType Directory -Path $CleanroomDir -Force | Out-Null

[System.IO.Compression.ZipFile]::ExtractToDirectory($ZipPath, $CleanroomDir)

# Audit extracted ZIP entries: zero settings.json and valid assets/locales/en.json
$ZipSettings = @(Get-ChildItem -Path $CleanroomDir -Filter 'settings.json' -Recurse -File -ErrorAction SilentlyContinue)
if ($ZipSettings.Count -gt 0) {
    throw "Extracted ZIP unexpectedly contains settings.json"
}

$CleanroomAppDir = Join-Path $CleanroomDir 'Replaylark'
$CleanroomExe = Join-Path $CleanroomAppDir 'Replaylark.exe'
Assert-PathExists $CleanroomExe 'cleanroom Replaylark.exe'

# 5a. Run --self-test-all inside isolated cleanroom folder
Write-Host '  [Cleanroom 1/2] Executing .\Replaylark.exe --self-test-all...'
$LogAll = Join-Path $CleanroomDir 'cleanroom_selftest_all.log'
$ProcAll = Start-Process -FilePath $CleanroomExe `
    -ArgumentList '--self-test-all' `
    -WorkingDirectory $CleanroomAppDir `
    -Wait -PassThru -NoNewWindow `
    -RedirectStandardOutput $LogAll

if (Test-Path $LogAll) {
    Get-Content $LogAll | Select-Object -Last 18 | ForEach-Object { Write-Host "    $_" }
}
if ($ProcAll.ExitCode -ne 0) {
    throw "Cleanroom --self-test-all FAILED with exit code $($ProcAll.ExitCode)"
}
Write-Host '  [PASS] Cleanroom --self-test-all exited 0.'

# 5b. Simulate read-only installation folder and run --self-test-hw -> verify LocalAppData fallback
Write-Host '  [Cleanroom 2/2] Simulating read-only folder & verifying LocalAppData fallback...'
$CleanroomData = Join-Path $CleanroomAppDir 'data'
if (Test-Path $CleanroomData) {
    Remove-Item -Path $CleanroomData -Recurse -Force
}
# Deny creating files/subdirectories in the cleanroom app folder (simulating Program Files)
# while preserving Read & Execute permissions on Replaylark.exe and runtime/ReplaylarkCore.exe.
cmd /c "icacls `"$CleanroomAppDir`" /deny `"${env:USERNAME}:(WD,AD)`" > nul"
if ($LASTEXITCODE -ne 0) {
    throw "Failed to apply read-only ACL to $CleanroomAppDir"
}

$LogRo = Join-Path $CleanroomDir 'cleanroom_readonly_hw.log'
$RoExit = 1
$RoOutput = ''
try {
    $ProcRo = Start-Process -FilePath $CleanroomExe `
        -ArgumentList '--self-test-hw' `
        -WorkingDirectory $CleanroomAppDir `
        -Wait -PassThru -NoNewWindow `
        -RedirectStandardOutput $LogRo
    $RoExit = $ProcRo.ExitCode
    if (Test-Path $LogRo) {
        $RoOutput = Get-Content $LogRo -Raw
    }
} finally {
    # Always restore write permissions so cleanup succeeds
    cmd /c "icacls `"$CleanroomAppDir`" /remove:d `"$env:USERNAME`" /T /C > nul 2>&1"
}

if ($RoExit -ne 0) {
    Write-Host $RoOutput
    throw "Cleanroom read-only --self-test-hw FAILED with exit code $RoExit"
}
if ($RoOutput -notmatch 'mode=localappdata_fallback') {
    Write-Host $RoOutput
    throw "Cleanroom read-only check did not report mode=localappdata_fallback"
}
Write-Host '  [PASS] Cleanroom read-only fallback verified (mode=localappdata_fallback, exit 0).'

# 6. Cleanup staging and cleanroom directories
Write-Host '[5/5] Cleaning up release/staging/ and cleanroom temp directory...'
if (Test-Path $CleanroomDir) {
    Remove-Item -Path $CleanroomDir -Recurse -Force
}
if (Test-Path $StagingParent) {
    Remove-Item -Path $StagingParent -Recurse -Force
}

Write-Host '========================================================================'
Write-Host "[PASS] Portable release verified: $ZipPath"
Write-Host "[PASS] ZIP Size : $ZipMb MB"
Write-Host "[PASS] SHA-256  : $($HashObj.Hash.ToLower())"
Write-Host '========================================================================'
exit 0
