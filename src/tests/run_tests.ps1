# SH3Fix unit tests and Direct3D smoke tests. Run from the SH3Fix checkout:
#   powershell -NoProfile -ExecutionPolicy Bypass -File src\tests\run_tests.ps1
# Pass -LlvmMingw and -MinHook for a standalone checkout. Exit code 0 = all passed.
param(
    [string]$LlvmMingw = "$PSScriptRoot\..\..\..\opt\llvm-mingw-20261020-msvcrt-x86_64",
    [string]$MinHook = "$PSScriptRoot\..\..\..\opt\minhook-1.3.4",
    [string]$OutDirectory = "$PSScriptRoot\..\out\tests"
)
$ErrorActionPreference = "Stop"
$src = Split-Path $PSScriptRoot -Parent
$LlvmMingw = (Resolve-Path -LiteralPath $LlvmMingw).ProviderPath
$mh = (Resolve-Path -LiteralPath $MinHook).ProviderPath
$env:PATH = "$LlvmMingw\bin;$env:PATH"
New-Item -ItemType Directory -Force $OutDirectory | Out-Null
$out = (Resolve-Path -LiteralPath $OutDirectory).ProviderPath

function New-TestDirectory([string]$Name) {
    $target = [IO.Path]::GetFullPath((Join-Path $out $Name))
    if ((Split-Path $target -Parent) -ne $out) { throw "Invalid test directory: $target" }
    if (Test-Path -LiteralPath $target) {
        if ((Get-Item -Force -LiteralPath $target).Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "Test directory is a link: $target"
        }
        Remove-Item -Recurse -Force -LiteralPath $target
    }
    New-Item -ItemType Directory -Path $target | Out-Null
    return $target
}

$mhSrcs = @("$mh\src\buffer.c", "$mh\src\hook.c", "$mh\src\trampoline.c", "$mh\src\hde\hde32.c")
# Image base away from sh3.exe's 0x00400000: the plugin has fixed sh3.exe addresses that must not point into the test exe.
$common = @("-O2", "-Wall", "-Wno-unused-function", "-static", "-static-libgcc")
$fixedBase = @("-Wl,--image-base,0x01000000", "-Wl,--disable-dynamicbase")

# Windows can relocate the unit exe below 0x00600000 with the fixed-base flags. Its address guard still runs with ASLR.
& i686-w64-mingw32-clang @common "-Wl,--image-base,0x10000000" "-Wl,--dynamicbase" "-I$mh\include" "$PSScriptRoot\unit.c" @mhSrcs -o "$out\unit.exe" -luser32 -lgdi32 -lkernel32
if ($LASTEXITCODE -ne 0) { throw "unit.exe build failed" }
& i686-w64-mingw32-clang @common @fixedBase "$PSScriptRoot\smoke.c" -o "$out\smoke.exe" -luser32 -lgdi32
if ($LASTEXITCODE -ne 0) { throw "smoke.exe build failed" }
& i686-w64-mingw32-clang @common @fixedBase "$PSScriptRoot\ex_smoke.c" -o "$out\ex_smoke.exe" -luser32 -lgdi32
if ($LASTEXITCODE -ne 0) { throw "ex_smoke.exe build failed" }
# Every profile (out\<profile>\sh3fix.act + sh3fix.ini) and the dev build the smoke tests load
& powershell -NoProfile -ExecutionPolicy Bypass -File "$src\build.ps1" -LlvmMingw "$LlvmMingw" -MinHook "$mh"
if ($LASTEXITCODE -ne 0) { throw "sh3fix.act profile builds failed" }
& powershell -NoProfile -ExecutionPolicy Bypass -File "$src\build.ps1" -LlvmMingw "$LlvmMingw" -MinHook "$mh" -Profile dev
if ($LASTEXITCODE -ne 0) { throw "sh3fix.act dev build failed" }

$failed = 0
# Profile settings: merged over the reference sh3fix.ini, header replaced
$profiles = @{
    oae  = @{ Must = @("for OneAlex Extended","D3D9Ex=1", "OutputWidth=-1", "OutputHeight=-1", "LoadScreenMaxFps=10",
                       "FastTextureCompression=1", "FastLateBinding=1") }
    gwx  = @{ Must = @("for GWX", "D3D9Ex=0", "OutputWidth=0", "FastLateBinding=0") }
}
foreach ($f in @("README.txt", "CHECKLIST.txt")) {
    if (-not (Test-Path "$src\out\oae\$f")) { Write-Host "FAIL profile oae: no $f in the build output"; $failed++ }
    if (Test-Path "$src\out\gwx\$f") { Write-Host "FAIL profile gwx: OAE's $f in the build output"; $failed++ }
}
foreach ($p in $profiles.Keys) {
    $ini = Get-Content -Raw "$src\out\$p\sh3fix.ini"
    if (-not (Test-Path "$src\out\$p\sh3fix.act")) { Write-Host "FAIL profile ${p}: no sh3fix.act"; $failed++ }
    foreach ($must in $profiles[$p].Must) { if (-not $ini.Contains($must)) { Write-Host "FAIL profile ${p}: sh3fix.ini lacks '$must'"; $failed++ } }
    foreach ($not in @("the reference file", "TestExFallback")) { if ($ini.Contains($not)) { Write-Host "FAIL profile ${p}: sh3fix.ini has '$not'"; $failed++ } }
}
# unit tests run in an empty folder (they create and delete files in the current directory)
$run = New-TestDirectory "unit_run"
Push-Location $run
try { & "$out\unit.exe"; if ($LASTEXITCODE -ne 0) { $failed++ } } finally { Pop-Location }
# Direct3D 9Ex facts on Windows d3d9 (todos/d3d9ex-default-pool.md; docs/d3d9ex.md); full output in ex_smoke.txt
& "$out\ex_smoke.exe" "$env:windir\SysWOW64\d3d9.dll" check > "$out\ex_smoke.txt"
if ($LASTEXITCODE -ne 0) { $failed++; Get-Content "$out\ex_smoke.txt" | Select-String -Context 1,0 "unexpected" | Out-Host }
Get-Content "$out\ex_smoke.txt" -Tail 1 | Out-Host

$configs = @(
    @{ Name = "plain";  Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`n";
       Must = @("game monitor \\.\DISPLAY"); MustNot = @("Monitor not found") },
    @{ Name = "aniso"; Args = @("aniso"); Ini = "[Display]`r`nBorderless=0`r`nAnisotropicFiltering=16`r`n";
       Must = @("SetSamplerState hook: MH_OK", "anisotropic filtering:") },
    @{ Name = "anisoex"; Args = @("aniso"); Ini = "[Display]`r`nBorderless=0`r`nAnisotropicFiltering=16`r`n[System]`r`nD3D9Ex=1`r`n";
       Must = @("is a 9Ex device", "SetSamplerState hook: MH_OK", "anisotropic filtering:") },
    # [Display] Monitor naming no monitor: the primary one, with a note
    @{ Name = "nomon";  Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`nMonitor=NOSUCHMONITOR`r`n";
       Must = @("(primary: [Display] Monitor not found)") },
    @{ Name = "scaled"; Args = @("scaled", 5120, 2880); Ini = "[Display]`r`nBorderless=0`r`nOutputWidth=2560`r`nOutputHeight=1440`r`nSupersample=2`r`n";
       MustNot = @("ws viewport") },   # diagnostic lines only with [Debug] Log=1
    @{ Name = "ws";     Args = @("ws");                  Ini = "[Display]`r`nBorderless=0`r`n[Widescreen]`r`nEnabled=1`r`nClipInterface=1`r`n[Debug]`r`nLog=1`r`n";
       Must = @("ws viewport") },
    # [System] D3D9Ex: a 9Ex device, managed resources in the default pool (smoke.exe checks the pools and contents)
    @{ Name = "ex";     Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`n[System]`r`nD3D9Ex=1`r`n";
       Must = @("comes from a new IDirect3D9Ex object", "is a 9Ex device", "resource creation hooks 6/6", "staging hooks 7/7",
                "D3D9Ex: created in the default pool instead of managed so far: 2 textures, 1 cube, 0 volume (~0 MB), 1 vertex buffers, 1 index buffers (~0 MB); 0 textures without dynamic, 0 failed",
                "D3D9Ex: static textures 2 created, 0 live; staging copies 3 made, freed 2 after the last level, 0 at load end, 1 with their texture; live ~0 MB (peak ~0 MB), 1 kept for textures written during play; 10 uploads, 0 failures") },
    # [System] FlipModel + MaxFrameLatency on the 9Ex device: frames go through an additional FLIPEX swap chain
    @{ Name = "flip";   Args = @("scaled", 3840, 2160);  Ini = "[Display]`r`nBorderless=0`r`nOutputWidth=1920`r`nOutputHeight=1080`r`nSupersample=2`r`n[System]`r`nD3D9Ex=1`r`nFlipModel=1`r`nMaxFrameLatency=1`r`n";
       Must = @("flipModel=1 maxFrameLatency=1", "is a 9Ex device", "flip model: swap chain ", "2 buffers, synced to the refresh rate", "MaxFrameLatency: 3 -> 1 (0x0)");
       MustNot = @("flip model: CreateAdditionalSwapChain", "StretchRect into the flip chain failed") },
    # FlipModel without D3D9Ex: ignored
    @{ Name = "flipnoex"; Args = @("plain");             Ini = "[Display]`r`nBorderless=0`r`n[System]`r`nFlipModel=1`r`n";
       Must = @("FlipModel/MaxFrameLatency ignored"); MustNot = @("flip model: swap chain") },
    # D3D9Ex=2: dynamic default textures (Phase 2 way)
    @{ Name = "ex2";    Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`n[System]`r`nD3D9Ex=2`r`n";
       Must = @("is a 9Ex device", "become dynamic default textures",
                "D3D9Ex: created in the default pool instead of managed so far: 2 textures, 1 cube"); MustNot = @("staging hooks") },
    # [System] D3D9Dll: the game gets (and SH3Fix hooks) a copy of the system d3d9.dll in a subfolder, as with DXVK
    @{ Name = "alt";    Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`nPillarbox=0`r`n[System]`r`nD3D9Dll=alt\d3d9.dll`r`n";
       Must = @("d3d9 runtime: $out\smoke_alt\alt\d3d9.dll", "hook system IDirect3D9::CreateDevice ($out\smoke_alt\alt\d3d9.dll): MH_OK",
                "-> D3D9Dll object") },
    # D3D9Dll + supersampled scaled output: the black bars go into the backbuffer and Present covers the whole window
    @{ Name = "altss";  Args = @("scaled", 5120, 2880); Ini = "[Display]`r`nBorderless=0`r`nOutputWidth=2560`r`nOutputHeight=1440`r`nSupersample=2`r`n[System]`r`nD3D9Dll=alt\d3d9.dll`r`n";
       Must = @("window-shaped region, presented to the whole window (D3D9Dll runtime)") },
    # D3D9Dll + Supersample=1 + black bars (800x600 window): 2x supersampling switched on automatically
    @{ Name = "altauto"; Args = @("scaled", 3840, 2160); Ini = "[Display]`r`nBorderless=0`r`n[System]`r`nD3D9Dll=alt\d3d9.dll`r`n";
       Must = @("2x switched on automatically", "window-shaped region, presented to the whole window (D3D9Dll runtime)") },
    # D3D9Ex with D3D9Dll: refused, plain device
    @{ Name = "altex";  Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`nPillarbox=0`r`n[System]`r`nD3D9Dll=alt\d3d9.dll`r`nD3D9Ex=1`r`n";
       Must = @("D3D9Ex=1 ignored"); MustNot = @("comes from a new IDirect3D9Ex object", "is a 9Ex device") }
)
foreach ($c in $configs) {
    $d = New-TestDirectory "smoke_$($c.Name)"
    Copy-Item "$src\out\dev\sh3fix.act" $d
    Set-Content -Path "$d\sh3fix.ini" -Value $c.Ini -NoNewline -Encoding ascii
    if ($c.Name -like "alt*") { New-Item -ItemType Directory -Force "$d\alt" | Out-Null; Copy-Item "$env:windir\SysWOW64\d3d9.dll" "$d\alt\d3d9.dll" }
    & "$out\smoke.exe" "$d\sh3fix.act" @($c.Args)
    if ($LASTEXITCODE -ne 0) { $failed++ }
    $log = Get-Content "$d\sh3fix.log" -Raw
    foreach ($must in @("sh3fix.act build: profile dev", "Direct3DCreate9 body: MH_OK", "act: System32 Direct3DCreate9",
                      "device hooks: MH_OK", "hook system IDirect3D9::CreateDevice", "hooks enabled: MH_OK", "sh3fix unloading",
                      "memory at exit: private") + @($c.Must | Where-Object { $_ })) {
        if (-not $log.Contains($must)) { Write-Host "FAIL smoke $($c.Name): sh3fix.log lacks '$must'"; $failed++ }
    }
    foreach ($not in @($c.MustNot | Where-Object { $_ })) {
        if ($log.Contains($not)) { Write-Host "FAIL smoke $($c.Name): sh3fix.log has '$not'"; $failed++ }
    }
    if ($log -match "CRASH") { Write-Host "FAIL smoke $($c.Name): crash logged"; $failed++ }
}
if ($failed) { Write-Host "TESTS FAILED ($failed)"; exit 1 }
Write-Host "all tests passed"
