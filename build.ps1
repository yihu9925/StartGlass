#requires -Version 5.1
<#
    StartGlass build script.

    Requirements:
      - Visual Studio (Desktop development with C++) for the injected mod DLL
        (C++/WinRT + Windows SDK, MSVC toolchain).
      - MinGW-w64 (g++ / windres) for the tray host exe.

    Usage:
      powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
      powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -MinGWBin "D:\mingw64\bin"
#>
param(
    [string]$MinGWBin = ""
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$src = Join-Path $root "src"
$mod = Join-Path $src "mod"
$build = Join-Path $root "build"
New-Item -ItemType Directory -Force -Path $build | Out-Null
$buildFwd = ($build -replace '\\', '/') + '/'

if (-not $MinGWBin) {
    $candidates = @()
    $cmd = Get-Command g++.exe -ErrorAction SilentlyContinue
    if ($cmd) { $candidates += (Split-Path -Parent $cmd.Source) }
    $candidates += "D:\mingw64\bin", "C:\msys64\mingw64\bin", "C:\mingw64\bin"
    $MinGWBin = $candidates | Where-Object { Test-Path (Join-Path $_ "g++.exe") } | Select-Object -First 1
}
if (-not $MinGWBin) {
    throw "MinGW-w64 not found. Install it or pass -MinGWBin <dir> pointing at g++.exe/windres.exe."
}

# ---- 1. Mod DLL (MSVC, C++/WinRT) ----
$vswhere = Join-Path ${env:ProgramFiles(x86)} "Microsoft Visual Studio\Installer\vswhere.exe"
if (-not (Test-Path $vswhere)) {
    throw "vswhere.exe not found. Install Visual Studio with the 'Desktop development with C++' workload."
}
$vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (-not $vs) { throw "No Visual Studio C++ toolchain found." }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) { throw "vcvars64.bat not found: $vcvars" }

$bat = Join-Path $build "_build_mod.bat"
$lines = @(
    "@echo off",
    "call `"$vcvars`" >nul 2>&1",
    "if errorlevel 1 exit /b 1",
    "cd /d `"$mod`"",
    "cl /nologo /c /std:c++17 /EHsc /MT /O2 /utf-8 /D_SILENCE_EXPERIMENTAL_COROUTINE_DEPRECATION_WARNINGS /DWIN32 /D_WINDOWS /DUNICODE /D_UNICODE /I third_party\minhook /I `"%WindowsSdkDir%Include\%WindowsSDKVersion%um`" /I `"%WindowsSdkDir%Include\%WindowsSDKVersion%shared`" /I `"%WindowsSdkDir%Include\%WindowsSDKVersion%winrt`" /I `"%WindowsSdkDir%Include\%WindowsSDKVersion%cppwinrt`" /Fo`"$buildFwd`" startglass_mod.cpp third_party\minhook\buffer.c third_party\minhook\hook.c third_party\minhook\trampoline.c third_party\minhook\hde\hde64.c",
    "if errorlevel 1 exit /b 1",
    "link /nologo /DLL /OUT:`"$build\StartGlassMod.dll`" /DEF:StartGlassMod.def /BREPRO `"$build\startglass_mod.obj`" `"$build\buffer.obj`" `"$build\hook.obj`" `"$build\trampoline.obj`" `"$build\hde64.obj`" windowsapp.lib user32.lib ole32.lib",
    "exit /b %errorlevel%"
)
Set-Content -Path $bat -Value $lines -Encoding ASCII
& cmd.exe /c "`"$bat`""
$modExit = $LASTEXITCODE
Remove-Item $bat -Force -ErrorAction SilentlyContinue
if ($modExit -ne 0) { throw "Mod build failed (exit $modExit)." }

# ---- 2. Tray host (MinGW-w64) ----
$windres = Join-Path $MinGWBin "windres.exe"
$gxx = Join-Path $MinGWBin "g++.exe"
if (-not (Test-Path $windres) -or -not (Test-Path $gxx)) {
    throw "MinGW-w64 not found under $MinGWBin (need windres.exe and g++.exe)."
}

Push-Location $root
try {
    & $windres --codepage=65001 -I src -i src\app.rc -o build\app_res.o
    if ($LASTEXITCODE -ne 0) { throw "windres failed." }
    & $gxx -std=c++17 -municode -mwindows -O2 -s -finput-charset=UTF-8 -fexec-charset=UTF-8 `
        -static -static-libgcc -static-libstdc++ -Wall -Wextra -Wno-unused-parameter `
        src\startglass.cpp build\app_res.o -o build\StartGlass.exe `
        -lshell32 -luser32 -ladvapi32 -lgdi32 -lcomctl32 -lcomdlg32 -lkernel32
    if ($LASTEXITCODE -ne 0) { throw "Host build failed." }
} finally {
    Pop-Location
}

Write-Host ""
Write-Host "Build finished:"
Get-Item (Join-Path $build "StartGlassMod.dll"), (Join-Path $build "StartGlass.exe") |
    Select-Object Name, Length, LastWriteTime | Format-Table -AutoSize

# Keep only the deliverables in build/
Get-ChildItem -Path $build -File | Where-Object { $_.Extension -in ".obj", ".lib", ".exp", ".o" } |
    Remove-Item -Force -ErrorAction SilentlyContinue
