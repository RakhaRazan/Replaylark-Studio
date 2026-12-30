# Replaylark v1.2.0 - Automated Portable Release Build Script
# Compatible with Windows PowerShell 5.1+ (ASCII-safe)

$ErrorActionPreference = 'Stop'

$ScriptDir = Split-Path -Parent $MyInvocation.MyCommand.Path
$RepoRoot = (Resolve-Path (Join-Path $ScriptDir '..')).Path
Set-Location $RepoRoot

Write-Host '========================================================================'
Write-Host 'Replaylark v1.2.0 - Release Build & Runtime Hygiene Gate'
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

# 1. Configure and build x64-release preset
Write-Host '[1/4] Running cmake --preset x64-release...'
Invoke-BuildCommand 'cmake --preset x64-release'

Write-Host '[2/4] Running cmake --build --preset x64-release --config Release...'
Invoke-BuildCommand 'cmake --build --preset x64-release --config Release'

# 2. Verify executables exist in expected portable layout
$LauncherExe = Join-Path $RepoRoot 'Replaylark.exe'
$RuntimeDir = Join-Path $RepoRoot 'runtime'
$CoreExe = Join-Path $RuntimeDir 'ReplaylarkCore.exe'

if (-not (Test-Path $LauncherExe)) {
    throw "Missing root launcher binary: $LauncherExe"
}
if (-not (Test-Path $CoreExe)) {
    throw "Missing core binary: $CoreExe"
}

# 3. Copy ONLY required release runtime DLLs into ./runtime/ and strip forbidden files
Write-Host '[3/4] Syncing verified runtime DLLs into ./runtime/...'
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

# Final hygiene assertion on runtime/
$BadFiles = Get-ChildItem -Path $RuntimeDir -File | Where-Object {
    $_.Name -match '(?i)(x264|x265|cudart|cudnn|cublas|gtest|gmock|\.pdb$|\.lib$|\.exp$|\.ilk$|\.obj$)'
}
if ($BadFiles) {
    $names = ($BadFiles | ForEach-Object { $_.Name }) -join ', '
    throw "Hygiene gate FAILED - disallowed files remain in runtime/: $names"
}

# 4. Verify Win32 GUI subsystem (/SUBSYSTEM:WINDOWS) on both executables
Write-Host '[4/4] Verifying Win32 GUI subsystem on binaries...'
Test-Win32GuiSubsystem -ExePath $LauncherExe
Test-Win32GuiSubsystem -ExePath $CoreExe

$DllCount = @(Get-ChildItem -Path $RuntimeDir -Filter '*.dll' -File).Count
Write-Host "[PASS] Release build complete. Verified $DllCount runtime DLLs in ./runtime/."
exit 0
