# Replaylark v1.5.0 - Portable ZIP Packager & Isolated Cleanroom Validator
# Compatible with Windows PowerShell 5.1+ (ASCII-safe)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..')).Path
Set-Location $RepoRoot

$Version = 'v1.5.0'
$ReleaseDir = Join-Path $RepoRoot 'release'
$StagingParent = Join-Path $ReleaseDir 'staging'
$StagingRoot = Join-Path $StagingParent 'Replaylark'
$ZipName = "Replaylark-$Version-Windows-x64-Portable.zip"
$ZipPath = Join-Path $ReleaseDir $ZipName
$ZipShaPath = "$ZipPath.sha256"
$ShaPath = Join-Path $ReleaseDir 'SHA256SUMS.txt'
$CleanroomDir = Join-Path $env:TEMP 'Replaylark_Cleanroom_v150'

Write-Host '========================================================================'
Write-Host "Replaylark $Version - Portable ZIP Packager & Cleanroom Verification"
Write-Host '========================================================================'

function Assert-PathExists {
    param([string]$Path, [string]$Label)
    if (-not (Test-Path $Path)) {
        throw "Required $Label missing: $Path"
    }
}

function Parse-LastJsonLine {
    param([string]$LogPath)
    if (-not (Test-Path $LogPath)) {
        return $null
    }
    $lines = @(Get-Content -Path $LogPath -Encoding UTF8)
    for ($i = $lines.Count - 1; $i -ge 0; $i--) {
        $trimmed = ([string]$lines[$i]).Trim()
        if ($trimmed.StartsWith('{') -and $trimmed.EndsWith('}')) {
            try {
                return ($trimmed | ConvertFrom-Json)
            } catch {
                # Continue scanning upward
            }
        }
    }
    return $null
}

# 1. Verify required built inputs exist
Assert-PathExists (Join-Path $RepoRoot 'Replaylark.exe') 'launcher binary'
Assert-PathExists (Join-Path $RepoRoot 'runtime\ReplaylarkCore.exe') 'core binary'
Assert-PathExists (Join-Path $RepoRoot 'runtime\web_ui\index.html') 'runtime/web_ui/index.html'
Assert-PathExists (Join-Path $RepoRoot 'assets\demo\replaylark_demo_pitch.mp4') 'assets/demo/replaylark_demo_pitch.mp4'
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

# runtime/ (ReplaylarkCore.exe + verified DLLs + web_ui/)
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

$StagedWebUi = Join-Path $StagedRuntime 'web_ui'
New-Item -ItemType Directory -Path $StagedWebUi -Force | Out-Null
Copy-Item -Path (Join-Path $RepoRoot 'runtime\web_ui\*') -Destination $StagedWebUi -Recurse -Force
Assert-PathExists (Join-Path $StagedWebUi 'index.html') 'staged runtime/web_ui/index.html'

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

# Verify all 13 locale JSON files are staged and en.json parses cleanly
$LocaleCount = @(Get-ChildItem -Path (Join-Path $StagedAssets 'locales') -Filter '*.json' -File).Count
if ($LocaleCount -lt 13) {
    throw "Expected 13 locale JSON files in assets/locales/, found $LocaleCount"
}
$StagedEnLocale = Join-Path $StagedAssets 'locales\en.json'
Assert-PathExists $StagedEnLocale 'assets/locales/en.json'
try {
    $null = Get-Content -Path $StagedEnLocale -Raw -Encoding UTF8 | ConvertFrom-Json
} catch {
    throw "Invalid JSON in assets/locales/en.json: $($_.Exception.Message)"
}

# models/ (README.txt only - ZERO .onnx or .pt weights bundled)
$StagedModels = Join-Path $StagingRoot 'models'
New-Item -ItemType Directory -Path $StagedModels -Force | Out-Null
Copy-Item -Path (Join-Path $RepoRoot 'models\README.txt') -Destination $StagedModels -Force

# 3. Compress to portable ZIP, run strict ZIP entry hygiene audit, and generate SHA256SUMS.txt
Write-Host "[2/5] Compressing $ZipName (Optimal) and running ZIP hygiene audit..."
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

# Automated ZIP hygiene audit over every entry in the final archive
$ForbiddenZipHits = @()
$ZipArchive = [System.IO.Compression.ZipFile]::OpenRead($ZipPath)
try {
    foreach ($entry in $ZipArchive.Entries) {
        $norm = $entry.FullName -replace '\\', '/'
        $leaf = [System.IO.Path]::GetFileName($norm)
        if (
            $norm -match '(?i)(^|/)node_modules(/|$)' -or
            $norm -match '(?i)(^|/)samples(/|$)' -or
            $norm -match '(?i)(^|/)build(/|$)' -or
            $norm -match '(?i)(^|/)\.git(/|$)' -or
            $norm -match '(?i)\.onnx$' -or
            $norm -match '(?i)\.pt$' -or
            $leaf -match '(?i)^settings\.json$' -or
            $leaf -match '(?i)\.db($|-wal$|-shm$|-journal$)' -or
            $leaf -match '(?i)\.pdb$' -or
            $leaf -match '(?i)\.log$' -or
            ($leaf -match '(?i)d\.dll$' -and $leaf -notmatch '(?i)^dav1d\.dll$') -or
            $leaf -match '(?i)(x264|x265|vidstab|cudart|cudnn|cublas)'
        ) {
            $ForbiddenZipHits += $norm
        }
    }
} finally {
    $ZipArchive.Dispose()
}

if ($ForbiddenZipHits.Count -gt 0) {
    $joined = $ForbiddenZipHits -join ', '
    throw "ZIP hygiene audit FAILED - forbidden entries found in ${ZipName}: $joined"
}
Write-Host '[PASS] ZIP hygiene audit: 0 forbidden files/DLLs.'

$HashObj = Get-FileHash -Path $ZipPath -Algorithm SHA256
$ShaLine = "$($HashObj.Hash.ToLower())  $ZipName"
Set-Content -Path $ShaPath -Value $ShaLine -Encoding ASCII
Set-Content -Path $ZipShaPath -Value $ShaLine -Encoding ASCII

# 4. Print inventory & DLL audit report
Write-Host '[3/5] Generating inventory & DLL audit report...'
$AllStagedFiles = @(Get-ChildItem -Path $StagingRoot -Recurse -File)
$StagedBytes = ($AllStagedFiles | Measure-Object -Property Length -Sum).Sum
$StagedMb = [Math]::Round($StagedBytes / 1MB, 2)
$WebUiBytes = (Get-ChildItem -Path $StagedWebUi -Recurse -File | Measure-Object -Property Length -Sum).Sum
$WebUiKb = [Math]::Round($WebUiBytes / 1KB, 1)
$ZipBytes = (Get-Item $ZipPath).Length
$ZipMb = [Math]::Round($ZipBytes / 1MB, 2)
$StagedDlls = @(Get-ChildItem -Path $StagedRuntime -Filter '*.dll' -File | Sort-Object Name)

Write-Host '------------------------------------------------------------------------'
Write-Host "Inventory Report ($ZipName)"
Write-Host '------------------------------------------------------------------------'
Write-Host "Total staged files : $($AllStagedFiles.Count)"
Write-Host "Locale JSON files  : $LocaleCount"
Write-Host "Runtime DLL count  : $($StagedDlls.Count) (0 GPL x264/x265, 0 CUDA, 0 debug)"
Write-Host "runtime/web_ui/    : $WebUiKb KB"
Write-Host "Extracted size     : $StagedMb MB"
Write-Host "Compressed ZIP size: $ZipMb MB"
Write-Host "SHA-256            : $($HashObj.Hash.ToLower())"
Write-Host '------------------------------------------------------------------------'

# 5. Automated Isolated Cleanroom Gate (5 checks)
Write-Host "[4/5] Running Isolated Cleanroom Gate in $CleanroomDir..."
if (Test-Path $CleanroomDir) {
    cmd /c "icacls `"$CleanroomDir`" /remove:d `"$env:USERNAME`" /T /C > nul 2>&1"
    Remove-Item -Path $CleanroomDir -Recurse -Force
}
New-Item -ItemType Directory -Path $CleanroomDir -Force | Out-Null

[System.IO.Compression.ZipFile]::ExtractToDirectory($ZipPath, $CleanroomDir)

$CleanroomAppDir = Join-Path $CleanroomDir 'Replaylark'
$CleanroomExe = Join-Path $CleanroomAppDir 'Replaylark.exe'
Assert-PathExists $CleanroomExe 'cleanroom Replaylark.exe'

# Check 1: .\Replaylark.exe --self-test-all
Write-Host '  [Cleanroom 1/5] Executing .\Replaylark.exe --self-test-all...'
$Log1 = Join-Path $CleanroomDir 'cleanroom_1_selftest_all.log'
$Proc1 = Start-Process -FilePath $CleanroomExe `
    -ArgumentList '--self-test-all' `
    -WorkingDirectory $CleanroomAppDir `
    -Wait -PassThru -NoNewWindow `
    -RedirectStandardOutput $Log1
if ($Proc1.ExitCode -ne 0) {
    if (Test-Path $Log1) { Get-Content $Log1 | Select-Object -Last 25 | ForEach-Object { Write-Host "    $_" } }
    throw "Cleanroom [1/5] --self-test-all FAILED with exit code $($Proc1.ExitCode)"
}
$Json1 = Parse-LastJsonLine -LogPath $Log1
$PeakRamAuto = if ($Json1 -and $null -ne $Json1.peak_ram_mb) { [Math]::Round([double]$Json1.peak_ram_mb, 1) } else { 0.0 }
Write-Host "  [PASS] Cleanroom 1/5 (--self-test-all): exit 0, Peak RAM=$PeakRamAuto MB"

# Check 2: .\Replaylark.exe --self-test-all --force-cpu (Peak RAM < 850 MB)
Write-Host '  [Cleanroom 2/5] Executing .\Replaylark.exe --self-test-all --force-cpu...'
$Log2 = Join-Path $CleanroomDir 'cleanroom_2_selftest_cpu.log'
$Proc2 = Start-Process -FilePath $CleanroomExe `
    -ArgumentList '--self-test-all', '--force-cpu' `
    -WorkingDirectory $CleanroomAppDir `
    -Wait -PassThru -NoNewWindow `
    -RedirectStandardOutput $Log2
if ($Proc2.ExitCode -ne 0) {
    if (Test-Path $Log2) { Get-Content $Log2 | Select-Object -Last 25 | ForEach-Object { Write-Host "    $_" } }
    throw "Cleanroom [2/5] --self-test-all --force-cpu FAILED with exit code $($Proc2.ExitCode)"
}
$Json2 = Parse-LastJsonLine -LogPath $Log2
if (-not $Json2) {
    throw "Cleanroom [2/5] failed to parse JSON summary from $Log2"
}
$PeakRamCpu = [Math]::Round([double]$Json2.peak_ram_mb, 1)
if ($PeakRamCpu -ge 850.0) {
    throw "Cleanroom [2/5] Peak RAM exceeded 850 MB budget: $PeakRamCpu MB"
}
Write-Host "  [PASS] Cleanroom 2/5 (--self-test-all --force-cpu): exit 0, Peak RAM=$PeakRamCpu MB (< 850 MB)"

# Check 3: .\Replaylark.exe --self-test-v2-bridge
Write-Host '  [Cleanroom 3/5] Executing .\Replaylark.exe --self-test-v2-bridge...'
$Log3 = Join-Path $CleanroomDir 'cleanroom_3_v2_bridge.log'
$Proc3 = Start-Process -FilePath $CleanroomExe `
    -ArgumentList '--self-test-v2-bridge' `
    -WorkingDirectory $CleanroomAppDir `
    -Wait -PassThru -NoNewWindow `
    -RedirectStandardOutput $Log3
if ($Proc3.ExitCode -ne 0) {
    if (Test-Path $Log3) { Get-Content $Log3 | ForEach-Object { Write-Host "    $_" } }
    throw "Cleanroom [3/5] --self-test-v2-bridge FAILED with exit code $($Proc3.ExitCode)"
}
$Json3 = Parse-LastJsonLine -LogPath $Log3
if (-not $Json3) {
    throw "Cleanroom [3/5] failed to parse JSON output from $Log3"
}
if ($Json3.ui_language -ne 'en') {
    throw "Cleanroom [3/5] expected ui_language=='en', got '$($Json3.ui_language)'"
}
if ($Json3.appVersion -ne '1.5.0') {
    throw "Cleanroom [3/5] expected appVersion=='1.5.0', got '$($Json3.appVersion)'"
}
$NormWebUi = ($Json3.web_ui_dir -replace '\\', '/')
if ($NormWebUi -notmatch 'runtime/web_ui$') {
    throw "Cleanroom [3/5] expected web_ui resolved from runtime/web_ui, got '$($Json3.web_ui_dir)'"
}
Write-Host "  [PASS] Cleanroom 3/5 (--self-test-v2-bridge): exit 0, ui_language=en, appVersion=1.5.0, web_ui=$NormWebUi"

# Check 4: .\Replaylark.exe --self-test-v2-bridge --force-child-hwnd
Write-Host '  [Cleanroom 4/5] Executing .\Replaylark.exe --self-test-v2-bridge --force-child-hwnd...'
$Log4 = Join-Path $CleanroomDir 'cleanroom_4_child_hwnd.log'
$Proc4 = Start-Process -FilePath $CleanroomExe `
    -ArgumentList '--self-test-v2-bridge', '--force-child-hwnd' `
    -WorkingDirectory $CleanroomAppDir `
    -Wait -PassThru -NoNewWindow `
    -RedirectStandardOutput $Log4
if ($Proc4.ExitCode -ne 0) {
    if (Test-Path $Log4) { Get-Content $Log4 | ForEach-Object { Write-Host "    $_" } }
    throw "Cleanroom [4/5] --self-test-v2-bridge --force-child-hwnd FAILED with exit code $($Proc4.ExitCode)"
}
$Json4 = Parse-LastJsonLine -LogPath $Log4
if (-not $Json4 -or $Json4.details.composition_mode -ne 'child_hwnd_fallback') {
    throw "Cleanroom [4/5] did not select child_hwnd_fallback"
}
Write-Host '  [PASS] Cleanroom 4/5 (--self-test-v2-bridge --force-child-hwnd): exit 0, composition_mode=child_hwnd_fallback'

# Check 5: Read-only folder -> --self-test-hw + --self-test-v2-bridge -> verify %LOCALAPPDATA%\Replaylark\ fallback
Write-Host '  [Cleanroom 5/5] Marking cleanroom read-only & verifying LocalAppData fallback...'
foreach ($sub in @('data', 'logs')) {
    $subPath = Join-Path $CleanroomAppDir $sub
    if (Test-Path $subPath) {
        Remove-Item -Path $subPath -Recurse -Force
    }
}

cmd /c "icacls `"$CleanroomAppDir`" /deny `"${env:USERNAME}:(WD,AD)`" > nul"
if ($LASTEXITCODE -ne 0) {
    throw "Failed to apply read-only ACL to $CleanroomAppDir"
}

$Log5Hw = Join-Path $CleanroomDir 'cleanroom_5a_readonly_hw.log'
$Log5Br = Join-Path $CleanroomDir 'cleanroom_5b_readonly_bridge.log'
$RoHwExit = 1
$RoBrExit = 1
$RoHwOutput = ''
$Json5Br = $null
try {
    $Proc5a = Start-Process -FilePath $CleanroomExe `
        -ArgumentList '--self-test-hw' `
        -WorkingDirectory $CleanroomAppDir `
        -Wait -PassThru -NoNewWindow `
        -RedirectStandardOutput $Log5Hw
    $RoHwExit = $Proc5a.ExitCode
    if (Test-Path $Log5Hw) {
        $RoHwOutput = Get-Content $Log5Hw -Raw
    }

    $Proc5b = Start-Process -FilePath $CleanroomExe `
        -ArgumentList '--self-test-v2-bridge' `
        -WorkingDirectory $CleanroomAppDir `
        -Wait -PassThru -NoNewWindow `
        -RedirectStandardOutput $Log5Br
    $RoBrExit = $Proc5b.ExitCode
    $Json5Br = Parse-LastJsonLine -LogPath $Log5Br
} finally {
    cmd /c "icacls `"$CleanroomAppDir`" /remove:d `"$env:USERNAME`" /T /C > nul 2>&1"
}

if ($RoHwExit -ne 0 -or $RoHwOutput -notmatch 'mode=localappdata_fallback') {
    Write-Host $RoHwOutput
    throw "Cleanroom [5/5] read-only --self-test-hw FAILED (exit=$RoHwExit)"
}
if ($RoBrExit -ne 0 -or -not $Json5Br -or $Json5Br.storage_mode -ne 'localappdata_fallback') {
    if (Test-Path $Log5Br) { Get-Content $Log5Br | ForEach-Object { Write-Host "    $_" } }
    throw "Cleanroom [5/5] read-only --self-test-v2-bridge FAILED (exit=$RoBrExit)"
}
if ($Json5Br.webview2_cache_dir -notmatch '(?i)Replaylark.*webview2_cache$') {
    throw "Cleanroom [5/5] unexpected webview2_cache_dir: $($Json5Br.webview2_cache_dir)"
}
Write-Host "  [PASS] Cleanroom 5/5 (read-only --self-test-hw & --self-test-v2-bridge): exit 0, storage_mode=localappdata_fallback, webview2_cache=$($Json5Br.webview2_cache_dir)"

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
Write-Host "[PASS] ZIP Size        : $ZipMb MB"
Write-Host "[PASS] Extracted Size  : $StagedMb MB"
Write-Host "[PASS] runtime/web_ui/ : $WebUiKb KB"
Write-Host "[PASS] Peak RAM (auto) : $PeakRamAuto MB | (force-cpu): $PeakRamCpu MB"
Write-Host "[PASS] SHA-256         : $($HashObj.Hash.ToLower())"
Write-Host '========================================================================'
exit 0
