# Build RivePlayer.aex (Windows x64): the Rive Player effect for After Effects. Windows counterpart of build.sh.
#   .\build.ps1                  configure + build + stage in %USERPROFILE%\AE-Dev-Plugins
#   .\build.ps1 clean            wipe the build folder first
#   .\build.ps1 runtime          clone rive-runtime at the pinned commit and build its static libraries (once, long)
#   .\build.ps1 install          also copy into After Effects' Plug-ins folder (asks for administrator rights)
#   .\build.ps1 dist             also make a zip
#   .\build.ps1 -CoreOnly        only the core module and rv_frame.exe (no After Effects SDK needed)
# Needs: Visual Studio 2022 or its Build Tools with "Desktop development with C++" (MSVC, CMake and Ninja come with it).
# For `runtime`, also: Git for Windows (its bash), Python 3, GNU make and clang (the "C++ Clang tools for Windows"
# component of Visual Studio, or LLVM on the PATH).
# Deps (outside the repository), in %LOCALAPPDATA%\ae-plugin-deps:
#   AfterEffectsSDK   the Adobe After Effects SDK for Windows (your own download; or set AE_SDK)
#   rive-runtime      cloned and built by `.\build.ps1 runtime`; without it the plugin reads Rive CLI projects only
# Works in Windows PowerShell 5.1 and PowerShell 7 (ASCII only: 5.1 reads a file without BOM in the ANSI code page).
param(
    [ValidateSet("build", "clean", "runtime", "install", "dist")] [string] $Action = "build",
    [switch] $CoreOnly
)
$ErrorActionPreference = "Stop"
$Here = $PSScriptRoot
$Deps = Join-Path $env:LOCALAPPDATA "ae-plugin-deps"
$AeSdk = if ($env:AE_SDK) { $env:AE_SDK } else { Join-Path $Deps "AfterEffectsSDK" }
$Runtime = Join-Path $Deps "rive-runtime"
$RuntimeCommit = "1dde319384a71e542b3f65e70c9b274987f49de8"
$Build = if ($CoreOnly) { Join-Path $Deps "build-RivePlayer-core" } else { Join-Path $Deps "build-RivePlayer" }
$Stage = Join-Path $env:USERPROFILE "AE-Dev-Plugins"
New-Item -ItemType Directory -Force -Path $Deps | Out-Null

function Check([string] $what) {
    if ($LASTEXITCODE -ne 0) { throw "$what failed (exit code $LASTEXITCODE)" }
}

# 1. the MSVC environment (cl, link, rc, cmake, ninja), unless this shell already is a developer prompt
if (-not (Get-Command cl.exe -ErrorAction SilentlyContinue)) {
    $vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
    if (-not (Test-Path $vswhere)) { throw "Visual Studio not found: install Visual Studio 2022 (or its Build Tools) with 'Desktop development with C++'" }
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (-not $vs) { throw "Visual Studio has no C++ tools: add the 'Desktop development with C++' workload" }
    $vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
    foreach ($line in (cmd /c "`"$vcvars`" >nul && set")) {
        if ($line -match "^([^=]+)=(.*)$") { Set-Item -Path "env:$($Matches[1])" -Value $Matches[2] }
    }
    Write-Host "MSVC environment: $vs"
}

# 2. rive-runtime: the static libraries the .riv reader links (clang + ninja, as Rive builds them; no LTO so that
#    link.exe reads the objects)
if ($Action -eq "runtime") {
    $bash = Join-Path $env:ProgramFiles "Git\bin\bash.exe"
    if (-not (Test-Path $bash)) { throw "runtime: Git for Windows not found ($bash)" }
    foreach ($tool in @("git", "ninja", "clang++", "llvm-ar", "make", "fxc")) {
        if (-not (Get-Command $tool -ErrorAction SilentlyContinue)) { throw "runtime: '$tool' is not on the PATH" }
    }
    # the runtime's shader Makefile calls python3
    if (-not (Get-Command python3 -ErrorAction SilentlyContinue)) {
        $py = Get-Command python -ErrorAction SilentlyContinue
        if (-not $py) { throw "runtime: Python 3 is not on the PATH" }
        Copy-Item $py.Source (Join-Path (Split-Path $py.Source) "python3.exe")
    }
    if (-not (Test-Path (Join-Path $Runtime ".git"))) {
        git clone https://github.com/rive-app/rive-runtime.git $Runtime
        Check "git clone rive-runtime"
    }
    git -C $Runtime fetch origin $RuntimeCommit
    git -C $Runtime checkout --detach $RuntimeCommit
    Check "git checkout $RuntimeCommit"
    Push-Location (Join-Path $Runtime "renderer")
    try {
        & $bash -c "../build/build_rive.sh ninja release --no-lto --with_rive_tools --with_rive_scripting --with_rive_audio=external -- rive_pls_renderer rive luau_vm luau_compiler rive_harfbuzz rive_sheenbidi rive_yoga miniaudio rive_decoders libpng libjpeg libwebp zlib"
        Check "rive-runtime build"
    } finally { Pop-Location }
    Write-Host "rive-runtime built: $(Join-Path $Runtime 'renderer\out\release')"
    exit 0
}

# 3. configure + build
if ($Action -eq "clean" -and (Test-Path $Build)) { Remove-Item -Recurse -Force $Build }
if (-not $CoreOnly -and -not (Test-Path (Join-Path $AeSdk "Examples\Headers\AE_Effect.h"))) {
    throw "After Effects SDK not found in $AeSdk (download it from developer.adobe.com and unzip it there, or set AE_SDK)"
}
$coreFlag = if ($CoreOnly) { "ON" } else { "OFF" }
cmake -S $Here -B $Build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=cl "-DAE_SDK=$AeSdk" "-DRIVE_RT=$Runtime" "-DRV_CORE_ONLY=$coreFlag"
Check "cmake configure"
if ($CoreOnly) {
    cmake --build $Build
    Check "cmake build"
    Write-Host "built: $(Join-Path $Build 'rv_frame.exe')"
    exit 0
}
cmake --build $Build --target RivePlayer rv_frame
Check "cmake build"
$Aex = Join-Path $Build "RivePlayer.aex"
Write-Host "built: $Aex"

# 4. stage
New-Item -ItemType Directory -Force -Path $Stage | Out-Null
Copy-Item -Force $Aex (Join-Path $Stage "RivePlayer.aex")
Write-Host "staged: $(Join-Path $Stage 'RivePlayer.aex')"

# 5. install: <After Effects>\Support Files\Plug-ins\Rive\RivePlayer.aex (Program Files: administrator rights)
if ($Action -eq "install") {
    if (Get-Process -Name AfterFX -ErrorAction SilentlyContinue) { throw "install: quit After Effects first (the plugin is loaded)" }
    $ae = Get-ChildItem -Directory -Path (Join-Path $env:ProgramFiles "Adobe") -Filter "Adobe After Effects *" -ErrorAction SilentlyContinue |
        Sort-Object Name | Select-Object -Last 1
    if (-not $ae) { throw "After Effects not found in $(Join-Path $env:ProgramFiles 'Adobe')" }
    $dest = Join-Path $ae.FullName "Support Files\Plug-ins\Rive"
    $copy = "New-Item -ItemType Directory -Force -Path '$dest' | Out-Null; Copy-Item -Force '$Aex' '$dest\RivePlayer.aex'"
    $admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
    if ($admin) { Invoke-Expression $copy }
    else { Start-Process -Verb RunAs -Wait -FilePath powershell.exe -ArgumentList "-NoProfile", "-Command", $copy }
    if (-not (Test-Path (Join-Path $dest "RivePlayer.aex"))) { throw "install: copy to $dest failed" }
    Write-Host "installed: $dest\RivePlayer.aex  (restart After Effects)"
}

# 6. optional distributable zip
if ($Action -eq "dist") {
    $h = Get-Content (Join-Path $Here "src\RivePlayer.h") -Raw
    $v = @("MAJOR", "MINOR", "BUG") | ForEach-Object { if ($h -match "RV_$($_)_VERSION\s+(\d+)") { $Matches[1] } }
    $dist = Join-Path $Deps "dist"
    New-Item -ItemType Directory -Force -Path $dist | Out-Null
    $out = Join-Path $dist "RivePlayer-win64-$($v -join '.').zip"
    Compress-Archive -Force -Path $Aex -DestinationPath $out
    Write-Host "dist: $out"
}
