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
& i686-w64-mingw32-clang @common -shared "-Wl,--kill-at" "$PSScriptRoot\reshade_stub.c" -o "$out\reshade_stub.dll"
if ($LASTEXITCODE -ne 0) { throw "ReShade stand-in build failed" }
& i686-w64-mingw32-clang @common -shared "-Wl,--kill-at" -DSH3FIX_TEST_NO_EX "$PSScriptRoot\reshade_stub.c" -o "$out\reshade_stub_plain.dll"
if ($LASTEXITCODE -ne 0) { throw "plain ReShade stand-in build failed" }
# Every profile (out\<profile>\d3d9.dll + sh3fix.ini) and the dev build the smoke tests load
& powershell -NoProfile -ExecutionPolicy Bypass -File "$src\build.ps1" -LlvmMingw "$LlvmMingw" -MinHook "$mh"
if ($LASTEXITCODE -ne 0) { throw "SH3Fix profile builds failed" }
& powershell -NoProfile -ExecutionPolicy Bypass -File "$src\build.ps1" -LlvmMingw "$LlvmMingw" -MinHook "$mh" -Profile dev
if ($LASTEXITCODE -ne 0) { throw "SH3Fix dev build failed" }

$failed = 0
# Profile settings: merged over the reference sh3fix.ini, header replaced
$profiles = @{
    oae  = @{ Must = @("for OneAlex Extended", "SunHaloStrength=1") }
    gwx  = @{ Must = @("for GWX", "SunHaloStrength=3") }
    stock = @{ Must = @("for stock Silent Hunter 3", "DisplayWidth=0", "DisplayHeight=0", "GameWidth=-1", "GameHeight=-1",
                       "FixEventCamera=0", "SunHaloStrength=1") }
}
# The same in every profile of the experimental build (and [Widescreen] Enabled=1, checked below)
$everywhere = @("AnisotropicFiltering=16", "UiFilter=1", "NoDialogCursorWarp=1", "AlwaysActive=1", "BackgroundAudio=0",
                "NoPowerThrottling=1", "SkipIntro=0", "Supersample=1",
"OutputWidth=-1", "OutputHeight=-1", "D3D9Ex=1","LoadScreenMaxFps=10", "FastTextureCompression=1", "NoTextureCompression=0", "FastLateBinding=1", "FastMeshOptimizer=1",
                "FastLoaderLookup=1", "FastVertexWeld=1", "SkipLoadingFrameDraw=1", "FastTextureUpload=1", "ShipReflections=1",
                "Antialiasing=1", "Sharpen=0.3", "AmbientOcclusion=1", "SoftParticles=0.5", "Owners=0", "MeshData=0",
                "LowFragmentationHeap=1", "CompressPlainTextures=0", "ShareDuplicateTextures=1")
foreach ($f in @("README.txt", "CHECKLIST.txt")) {
    if (-not (Test-Path "$src\out\oae\$f")) { Write-Host "FAIL profile oae: no $f in the build output"; $failed++ }
    if (Test-Path "$src\out\gwx\$f") { Write-Host "FAIL profile gwx: OAE's $f in the build output"; $failed++ }
    if (Test-Path "$src\out\stock\$f") { Write-Host "FAIL profile stock: OAE's $f in the build output"; $failed++ }
}
foreach ($p in $profiles.Keys) {
    $ini = Get-Content -Raw "$src\out\$p\sh3fix.ini"
    foreach ($must in $profiles[$p].Must + $everywhere) { if (-not $ini.Contains("$must")) { Write-Host "FAIL profile ${p}: sh3fix.ini lacks '$must'"; $failed++ } }
    if ($ini -notmatch "(?ms)^\[Widescreen\][^\[]*?^Enabled=1\r?$") { Write-Host "FAIL profile ${p}: [Widescreen] is not on"; $failed++ }
    foreach ($not in @("the reference file", "TestExFallback")) { if ($ini.Contains($not)) { Write-Host "FAIL profile ${p}: sh3fix.ini has '$not'"; $failed++ } }
}
foreach ($p in @($profiles.Keys) + @("dev")) {
    if (-not (Test-Path "$src\out\$p\d3d9.dll" -PathType Leaf)) { Write-Host "FAIL profile ${p}: no d3d9.dll"; $failed++ }
    if (Test-Path "$src\out\$p\sh3fix.act") { Write-Host "FAIL profile ${p}: obsolete sh3fix.act"; $failed++ }
}
# unit tests run in an empty folder (they create and delete files in the current directory)
$run = New-TestDirectory "unit_run"
Push-Location $run
try { & "$out\unit.exe"; if ($LASTEXITCODE -ne 0) { $failed++ } } finally { Pop-Location }
# Direct3D 9Ex facts on Windows d3d9 (todos/d3d9ex-default-pool.md; docs/d3d9ex.md); full output in ex_smoke.txt
& "$out\ex_smoke.exe" "$env:windir\SysWOW64\d3d9.dll" check > "$out\ex_smoke.txt"
if ($LASTEXITCODE -ne 0) { $failed++; Get-Content "$out\ex_smoke.txt" | Select-String -Context 1,0 "unexpected" | Out-Host }
Get-Content "$out\ex_smoke.txt" -Tail 1 | Out-Host

$stockIni = (Get-Content -Raw "$src\out\stock\sh3fix.ini") -replace '(?m)^Borderless=1(?=\r?$)', 'Borderless=0'
$reshadeIni = "[Display]`r`nBorderless=0`r`nPillarbox=0`r`n[System]`r`nReShadeDll=reshade\d3d9.dll`r`n"
$configs = @(
    @{ Name = "stock"; Profile = "stock"; Args = @("stock"); Ini = $stockIni;
       MustNot = @("loading-screen refit hooks created", "loading screen: refit", "SkipIntro: patched") },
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
    # [PostProcess]: the readable depth buffer is put in at creation and again after Reset (two Resets would fail otherwise)
    @{ Name = "post";   Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`n[PostProcess]`r`nAntialiasing=1`r`nAmbientOcclusion=1`r`nSoftParticles=0.5`r`n";
       Must = @("readable depth buffer (INTZ)", "SoftParticles: DrawPrimitive hook MH_OK", "PostProcess: main view sh3.exe!0x004d90f0") },
    @{ Name = "postex"; Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`n[System]`r`nD3D9Ex=1`r`n[PostProcess]`r`nAmbientOcclusion=1`r`nSoftParticles=0.5`r`n";
       Must = @("is a 9Ex device", "readable depth buffer (INTZ)") },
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
       Must = @("d3d9 runtime: $out\smoke_alt\alt\d3d9.dll", "hook IDirect3D9::CreateDevice ($out\smoke_alt\alt\d3d9.dll): MH_OK",
                "-> D3D9Dll object") },
    # D3D9Dll + supersampled scaled output: the black bars go into the backbuffer and Present covers the whole window
    @{ Name = "altss";  Args = @("scaled", 5120, 2880); Ini = "[Display]`r`nBorderless=0`r`nOutputWidth=2560`r`nOutputHeight=1440`r`nSupersample=2`r`n[System]`r`nD3D9Dll=alt\d3d9.dll`r`n";
       Must = @("window-shaped region, presented to the whole window (D3D9Dll runtime)") },
    # D3D9Dll + Supersample=1 + black bars (800x600 window): 2x supersampling switched on automatically
    @{ Name = "altauto"; Args = @("scaled", 3840, 2160); Ini = "[Display]`r`nBorderless=0`r`n[System]`r`nD3D9Dll=alt\d3d9.dll`r`n";
       Must = @("2x switched on automatically", "window-shaped region, presented to the whole window (D3D9Dll runtime)") },
    # D3D9Ex with D3D9Dll: refused, plain device
    @{ Name = "altex";  Args = @("plain");               Ini = "[Display]`r`nBorderless=0`r`nPillarbox=0`r`n[System]`r`nD3D9Dll=alt\d3d9.dll`r`nD3D9Ex=1`r`n";
       Must = @("D3D9Ex=1 ignored"); MustNot = @("comes from a new IDirect3D9Ex object", "is a 9Ex device") },
    @{ Name = "reshade"; Args = @("plain"); Ini = $reshadeIni;
       Stub = "reshade_stub.dll"; StubCalls = @("Direct3DCreate9", "CreateDevice");
       Must = @("ReShade Direct3DCreate9 succeeded", "-> ReShade object"); MustNot = @("is a 9Ex device") },
    @{ Name = "reshadeex"; Args = @("plain"); Ini = $reshadeIni + "D3D9Ex=1`r`n";
       Stub = "reshade_stub.dll"; StubCalls = @("Direct3DCreate9Ex", "CreateDevice from 9Ex");
       Must = @("ReShade Direct3DCreate9Ex succeeded", "-> ReShade object", "is a 9Ex device", "resource creation hooks 6/6");
       MustNot = @("comes from a new IDirect3D9Ex object") },
    @{ Name = "reshadefallback"; Args = @("plain"); Ini = $reshadeIni + "D3D9Ex=1`r`n";
       Stub = "reshade_stub_plain.dll"; StubCalls = @("Direct3DCreate9", "CreateDevice");
       Must = @("ReShade Direct3DCreate9Ex unavailable", "-> ReShade object");
       MustNot = @("comes from a new IDirect3D9Ex object", "is a 9Ex device") },
    # A configured alternate runtime takes precedence; ReShade runs outside D3D9 in the Vulkan layer.
    @{ Name = "altreshade"; Args = @("plain"); Ini = $reshadeIni + "D3D9Dll=alt\d3d9.dll`r`nD3D9Ex=1`r`n";
       Stub = "reshade_stub.dll";
       Must = @("ReShadeDll ignored with D3D9Dll", "-> D3D9Dll object", "D3D9Ex=1 ignored");
       MustNot = @("-> ReShade object", "is a 9Ex device") },
    @{ Name = "reshadeself"; Args = @("plain"); Ini = $reshadeIni.Replace("reshade\d3d9.dll", "d3d9.dll") + "D3D9Ex=1`r`n";
       Must = @("has no ReShadeVersion export", "-> System32 object", "is a 9Ex device") },
    # A config pointing at the proxy itself must fall back to Windows without recursion.
    @{ Name = "self"; Args = @("plain"); Ini = "[Display]`r`nBorderless=0`r`nPillarbox=0`r`n[System]`r`nD3D9Dll=d3d9.dll`r`n";
       Must = @("has no usable Direct3DCreate9", "-> System32 object") }
)
foreach ($c in $configs) {
    $d = New-TestDirectory "smoke_$($c.Name)"
    $profile = if ($c.Profile) { $c.Profile } else { "dev" }
    Copy-Item "$src\out\$profile\d3d9.dll" $d
    Set-Content -Path "$d\sh3fix.ini" -Value $c.Ini -NoNewline -Encoding ascii
    if ($c.Name -like "alt*") { New-Item -ItemType Directory -Force "$d\alt" | Out-Null; Copy-Item "$env:windir\SysWOW64\d3d9.dll" "$d\alt\d3d9.dll" }
    if ($c.Stub) {
        New-Item -ItemType Directory -Path "$d\reshade" | Out-Null
        Copy-Item "$out\$($c.Stub)" "$d\reshade\d3d9.dll"
    }
    & "$out\smoke.exe" "$d\d3d9.dll" @($c.Args)
    if ($LASTEXITCODE -ne 0) { $failed++ }
    $log = Get-Content "$d\sh3fix.log" -Raw
    foreach ($must in @("d3d9.dll build: profile $profile", "proxy: Direct3DCreate9",
                      "device hooks: MH_OK", "hook IDirect3D9::CreateDevice", "hooks enabled: MH_OK", "sh3fix unloading",
                      "memory at exit: private") + @($c.Must | Where-Object { $_ })) {
        if (-not $log.Contains($must)) { Write-Host "FAIL smoke $($c.Name): sh3fix.log lacks '$must'"; $failed++ }
    }
    foreach ($not in @($c.MustNot | Where-Object { $_ })) {
        if ($log.Contains($not)) { Write-Host "FAIL smoke $($c.Name): sh3fix.log has '$not'"; $failed++ }
    }
    if ($log -match "CRASH") { Write-Host "FAIL smoke $($c.Name): crash logged"; $failed++ }
    if ($c.Stub) {
        $stubLog = "$d\reshade\reshade-test.log"
        $calls = if (Test-Path -LiteralPath $stubLog) { Get-Content -LiteralPath $stubLog }
        foreach ($call in $c.StubCalls) {
            if ($calls -notcontains $call) { Write-Host "FAIL smoke $($c.Name): ReShade stand-in did not call $call"; $failed++ }
        }
        if (!$c.StubCalls -and $calls) { Write-Host "FAIL smoke $($c.Name): ReShade D3D9 factory was called with an alternate runtime"; $failed++ }
    }
}
if ($failed) { Write-Host "TESTS FAILED ($failed)"; exit 1 }
Write-Host "all tests passed"
