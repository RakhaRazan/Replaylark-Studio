# Replaylark v2.0.0 - Automated Dual-Toolchain Portable Release Build Script
# Compatible with Windows PowerShell 5.1+ (ASCII-safe)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..')).Path
Set-Location $RepoRoot

Write-Host '========================================================================'
Write-Host 'Replaylark v2.0.0 - Dual-Toolchain Release Build & Runtime Hygiene Gate'
Write-Host '========================================================================'

function Find-VsDevEnv {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (Test-Path $vswhere) {
        $vsPath = & $vswhere -latest -products * -property installationPath
        if ($vsPath) {
            $vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
            if (Test-Path $vcvars) {
                return $vcvars
            }
        }
    }
    return $null
}

function Invoke-BuildCommand {
    param([string]$Cmd)
    $vcvars = Find-VsDevEnv
    if ($vcvars) {
        $full = "`"$vcvars`" > nul && $Cmd"
        cmd /c $full
    } else {
        cmd /c $Cmd
    }
    if ($LASTEXITCODE -ne 0) {
        throw "Build command failed with exit code ${LASTEXITCODE}: $Cmd"
    }
}

function Test-Win32GuiSubsystem {
    param([string]$ExePath)
    if (-not (Test-Path $ExePath)) {
        throw "Executable not found: $ExePath"
    }
    $bytes = [System.IO.File]::ReadAllBytes($ExePath)
    $peOffset = [BitConverter]::ToInt32($bytes, 0x3C)
    # OptionalHeader starts at peOffset + 24; Subsystem field is at OptionalHeader + 68 (0x44) -> peOffset + 0x5C
    $subsystem = [BitConverter]::ToUInt16($bytes, $peOffset + 0x5C)
    if ($subsystem -ne 2) {
        throw "Subsystem check FAILED for $ExePath (expected 2 = WINDOWS GUI, got $subsystem)"
    }
    Write-Host "[PASS] PE Subsystem check: $ExePath -> WINDOWS GUI (2)"
}

# 1. Stop any running Replaylark processes so binaries can be overwritten cleanly
Write-Host '[1/5] Stopping any running Replaylark / ReplaylarkCore processes...'
foreach ($procName in @('Replaylark', 'ReplaylarkCore', 'ReplaylarkV2')) {
    $running = Get-Process -Name $procName -ErrorAction SilentlyContinue
    if ($running) {
        Write-Host "  Stopping running process: $procName"
        Stop-Process -Name $procName -Force -ErrorAction SilentlyContinue
    }
}
Start-Sleep -Milliseconds 250

# 2. Build & lint ui-web/ frontend bundle (React + Tailwind v4 + Vite)
Write-Host '[2/5] Building & linting ui-web/ frontend bundle...'
$UiWebDir = Join-Path $RepoRoot 'ui-web'
$UiDistDir = Join-Path $UiWebDir 'dist'
if (-not (Test-Path (Join-Path $UiWebDir 'package.json'))) {
    throw "Missing ui-web/package.json at $UiWebDir"
}

Push-Location $UiWebDir
try {
    if (Test-Path (Join-Path $UiWebDir 'package-lock.json')) {
        Write-Host '  Running npm ci...'
        cmd /c 'npm ci'
        if ($LASTEXITCODE -ne 0) {
            Write-Host '  npm ci failed (lockfile update needed); running npm install...'
            cmd /c 'npm install'
            if ($LASTEXITCODE -ne 0) {
                throw "npm install failed with exit code $LASTEXITCODE"
            }
        }
    } else {
        Write-Host '  Running npm install...'
        cmd /c 'npm install'
        if ($LASTEXITCODE -ne 0) {
            throw "npm install failed with exit code $LASTEXITCODE"
        }
    }

    Write-Host '  Running npm run lint...'
    cmd /c 'npm run lint'
    if ($LASTEXITCODE -ne 0) {
        throw "npm run lint failed with exit code $LASTEXITCODE"
    }

    Write-Host '  Running npm run build...'
    cmd /c 'npm run build'
    if ($LASTEXITCODE -ne 0) {
        throw "npm run build failed with exit code $LASTEXITCODE"
    }
} finally {
    Pop-Location
}

if (-not (Test-Path (Join-Path $UiDistDir 'index.html'))) {
    throw "Frontend build did not produce $UiDistDir\index.html"
}

# 3. Configure and build C++20 x64-release preset
Write-Host '[3/5] Running cmake --preset x64-release and building Release...'
Invoke-BuildCommand 'cmake --preset x64-release'
Invoke-BuildCommand 'cmake --build --preset x64-release --config Release'

# Verify executables exist in expected portable layout
$LauncherExe = Join-Path $RepoRoot 'Replaylark.exe'
$RuntimeDir = Join-Path $RepoRoot 'runtime'
$CoreExe = Join-Path $RuntimeDir 'ReplaylarkCore.exe'

if (-not (Test-Path $LauncherExe)) {
    throw "Missing root launcher binary: $LauncherExe"
}
if (-not (Test-Path $CoreExe)) {
    throw "Missing core binary: $CoreExe"
}

# 4. Sync verified runtime DLLs and ui-web/dist/ -> runtime/web_ui/
Write-Host '[4/5] Syncing verified runtime DLLs and runtime/web_ui/...'
if (-not (Test-Path $RuntimeDir)) {
    New-Item -ItemType Directory -Path $RuntimeDir -Force | Out-Null
}

$AllowedDllPatterns = @(
    'avcodec*.dll',
    'avfilter*.dll',
    'avformat*.dll',
    'avutil*.dll',
    'swresample*.dll',
    'swscale*.dll',
    'dav1d*.dll',
    'openh264*.dll',
    'opencv_*.dll',
    'onnxruntime.dll',
    'DirectML.dll',
    'freetype*.dll',
    'brotlicommon.dll',
    'brotlidec.dll',
    'bz2.dll',
    'hpdf*.dll',
    'zlib*.dll',
    'libpng*.dll',
    'jpeg*.dll',
    'sqlite3.dll',
    'glfw3.dll',
    'spdlog.dll',
    'fmt.dll',
    'libwebp*.dll',
    'tiff*.dll',
    'vcruntime*.dll',
    'msvcp*.dll'
)

$DllSearchDirs = @(
    (Join-Path $RepoRoot 'build\x64-release\vcpkg_installed\x64-windows\bin'),
    (Join-Path $RepoRoot 'build\x64-release\_deps\onnxruntime_directml-src\runtimes\win-x64\native'),
    (Join-Path $RepoRoot 'build\x64-release\_deps\directml_redist-src\bin\x64-win')
)

foreach ($dir in $DllSearchDirs) {
    if (Test-Path $dir) {
        foreach ($pattern in $AllowedDllPatterns) {
            Get-ChildItem -Path $dir -Filter $pattern -File -ErrorAction SilentlyContinue | ForEach-Object {
                $dst = Join-Path $RuntimeDir $_.Name
                Copy-Item -Path $_.FullName -Destination $dst -Force
            }
        }
    }
}

# Strip any disallowed build/debug/test/GPL/CUDA artifacts from ./runtime/
$ForbiddenPatterns = @(
    '*.pdb',
    '*.lib',
    '*.exp',
    '*.ilk',
    '*.obj',
    'test_*.exe',
    'gtest*.dll',
    'gmock*.dll',
    'pkgconf*.dll',
    'brotlienc.dll',
    '*x264*',
    '*x265*',
    '*cudart*',
    '*cudnn*',
    '*cublas*'
)

foreach ($fpat in $ForbiddenPatterns) {
    Get-ChildItem -Path $RuntimeDir -Filter $fpat -File -ErrorAction SilentlyContinue | ForEach-Object {
        Write-Host "[STRIP] Removing disallowed file from runtime/: $($_.Name)"
        Remove-Item -Path $_.FullName -Force
    }
}

# Guard against vcpkg debug DLLs (*d.dll), while preserving dav1d.dll
Get-ChildItem -Path $RuntimeDir -Filter '*d.dll' -File -ErrorAction SilentlyContinue | ForEach-Object {
    if ($_.Name -notmatch '(?i)^dav1d\.dll$') {
        Write-Host "[STRIP] Removing debug DLL from runtime/: $($_.Name)"
        Remove-Item -Path $_.FullName -Force
    }
}

# Sync ui-web/dist/ -> runtime/web_ui/ cleanly
$RuntimeWebUiDir = Join-Path $RuntimeDir 'web_ui'
if (Test-Path $RuntimeWebUiDir) {
    Remove-Item -Path $RuntimeWebUiDir -Recurse -Force
}
New-Item -ItemType Directory -Path $RuntimeWebUiDir -Force | Out-Null
Copy-Item -Path (Join-Path $UiDistDir '*') -Destination $RuntimeWebUiDir -Recurse -Force

if (-not (Test-Path (Join-Path $RuntimeWebUiDir 'index.html'))) {
    throw "Failed to sync ui-web/dist/ into $RuntimeWebUiDir"
}

# Final hygiene assertion on runtime/
$BadFiles = Get-ChildItem -Path $RuntimeDir -File | Where-Object {
    $_.Name -match '(?i)(x264|x265|cudart|cudnn|cublas|gtest|gmock|\.pdb$|\.lib$|\.exp$|\.ilk$|\.obj$)'
}
if ($BadFiles) {
    $names = ($BadFiles | ForEach-Object { $_.Name }) -join ', '
    throw "Hygiene gate FAILED - disallowed files remain in runtime/: $names"
}

# 5. Verify Win32 GUI subsystem (/SUBSYSTEM:WINDOWS) on both executables
Write-Host '[5/5] Verifying Win32 GUI subsystem on binaries...'
Test-Win32GuiSubsystem -ExePath $LauncherExe
Test-Win32GuiSubsystem -ExePath $CoreExe

$DllCount = @(Get-ChildItem -Path $RuntimeDir -Filter '*.dll' -File).Count
$WebUiBytes = (Get-ChildItem -Path $RuntimeWebUiDir -Recurse -File | Measure-Object -Property Length -Sum).Sum
$WebUiKb = [Math]::Round($WebUiBytes / 1KB, 1)
Write-Host "[PASS] Release build complete. Verified $DllCount runtime DLLs and runtime/web_ui/ ($WebUiKb KB)."
exit 0
