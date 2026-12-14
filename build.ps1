# Build out\valorant-store.exe and out\ValorantStore.zip with MSVC.
#   powershell -ExecutionPolicy Bypass -File build.ps1
# With -Test it builds and runs tests\core.test.cpp instead (no WebView2 SDK needed).
# Needs Visual Studio (Build Tools is enough) with the "Desktop development with C++" workload.
# The WebView2 SDK is fetched from nuget.org on first build into third_party\ (not committed).
#
# ASCII-only on purpose: PowerShell 5.1 reads a BOM-less .ps1 as the ANSI codepage.
param([switch]$Test)
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
Set-Location $here
$ProgressPreference = "SilentlyContinue"   # PS 5.1 download progress bar is very slow

$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$vs = $null
if (Test-Path $vswhere) {
    $vs = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
}
if (-not $vs) { Write-Host "MSVC not found: install Visual Studio Build Tools with the C++ workload."; exit 1 }
$vcvars = Join-Path $vs "VC\Auxiliary\Build\vcvars64.bat"
$env:PATH = "$(Split-Path $vswhere);$env:PATH"   # vcvars calls vswhere by bare name
New-Item -ItemType Directory -Force -Path out | Out-Null
$cflags = "/nologo /utf-8 /std:c++20 /EHsc /permissive- /W3 /DUNICODE /D_UNICODE"

if ($Test) {
    # core.h reads JSON with Windows.Data.Json, hence windowsapp.lib.
    cmd /c "`"$vcvars`" >nul && cl $cflags /Od /Isrc tests\core.test.cpp /Fo:out\ /Fe:out\core-test.exe /link /SUBSYSTEM:CONSOLE windowsapp.lib"
    if ($LASTEXITCODE -ne 0) { Write-Host "Test build failed ($LASTEXITCODE)"; exit 1 }
    & out\core-test.exe
    exit $LASTEXITCODE
}

$wv2Ver = "1.0.4370.26"
$wv2 = Join-Path $here "third_party\webview2-$wv2Ver"
if (-not (Test-Path "$wv2\build\native\include\WebView2.h")) {
    Write-Host "Fetching WebView2 SDK $wv2Ver ..."
    New-Item -ItemType Directory -Force -Path $wv2 | Out-Null
    $zip = "$wv2.zip"
    try {
        Invoke-WebRequest "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/$wv2Ver" -OutFile $zip -UseBasicParsing -ErrorAction Stop
        Expand-Archive $zip $wv2 -Force -ErrorAction Stop
    } catch {
        Write-Host "WebView2 SDK download failed: $($_.Exception.Message)"
        exit 1
    } finally {
        Remove-Item $zip -ErrorAction SilentlyContinue
    }
}

$inc = "$wv2\build\native\include"
$loader = "$wv2\build\native\x64\WebView2LoaderStatic.lib"
# /O1 + /GL + /OPT:REF,ICF for size; /MT so users need no VC++ redistributable.
$libs = "user32.lib gdi32.lib ole32.lib shell32.lib advapi32.lib version.lib winhttp.lib dwmapi.lib windowsapp.lib"
# res\app.rc embeds src\ui.html, so a page change needs a rebuild too.
$exe = "out\valorant-store.exe"
$cmd = "rc /nologo /fo out\app.res res\app.rc && " +
       "cl $cflags /O1 /GL /Gy /MT /I`"$inc`" src\main.cpp out\app.res /Fo:out\ /Fe:$exe " +
       "/link /LTCG /OPT:REF /OPT:ICF /SUBSYSTEM:WINDOWS /MANIFEST:EMBED `"$loader`" $libs"
cmd /c "`"$vcvars`" >nul && $cmd"
if ($LASTEXITCODE -ne 0) { Write-Host "Build failed ($LASTEXITCODE)"; exit 1 }

# Release zip holding one ValorantStore folder: unzipped, that folder is where the app keeps its
# data (data\ next to the exe), so deleting it removes the app completely.
$pkg = "out\pkg\ValorantStore"
Remove-Item out\pkg -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force -Path $pkg | Out-Null
Copy-Item $exe $pkg
Compress-Archive -Path $pkg -DestinationPath out\ValorantStore.zip -Force
Remove-Item out\pkg -Recurse -Force

$size = [math]::Round((Get-Item $exe).Length / 1KB)
Write-Host "`nDone -> $exe ($size KB), out\ValorantStore.zip"
