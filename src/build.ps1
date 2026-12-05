# Build SH3Fix (a 32-bit Windows DLL) from Sh3Fix\*.c: the d3d9.dll proxy (default), or with -Act the SH3Fix.act that
# sh3.exe loads itself (act.c in place of proxy.c and d3d9.def; works with SH3 Enhancer's d3d9.dll still installed).
#
# Requirements (portable, no install needed):
#   - llvm-mingw (any recent release with the i686 target), e.g. llvm-mingw-20261020-msvcrt-x86_64
#     https://github.com/mstorsjo/llvm-mingw/releases
#   - MinHook 1.3.4 source, https://github.com/TsudaKageyu/minhook/releases/tag/v1.3.4
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -LlvmMingw <llvm-mingw folder> -MinHook <minhook folder> [-Act]
# Output: .\out\d3d9.dll, or with -Act .\out\SH3Fix.act
param(
    [Parameter(Mandatory = $true)][string]$LlvmMingw,
    [Parameter(Mandatory = $true)][string]$MinHook,
    [switch]$Act
)
$ErrorActionPreference = "Stop"
$env:PATH = "$LlvmMingw\bin;$env:PATH"
$out = Join-Path $PSScriptRoot "out"
New-Item -ItemType Directory -Force $out | Out-Null
$entry = if ($Act) { "act.c" } else { "proxy.c" }
$skip = if ($Act) { "proxy.c" } else { "act.c" }
$srcs = @(Get-ChildItem "$PSScriptRoot\Sh3Fix\*.c" | Where-Object Name -ne $skip | ForEach-Object FullName) +
        @("$MinHook\src\buffer.c", "$MinHook\src\hook.c", "$MinHook\src\trampoline.c", "$MinHook\src\hde\hde32.c")
$name = "d3d9.dll"; $defs = @()
if ($Act) { $name = "SH3Fix.act"; $defs = @("-DSH3FIX_ACT") }
else { $srcs += "$PSScriptRoot\Sh3Fix\d3d9.def" }
& i686-w64-mingw32-clang -O2 -Wall -Wno-unused-function -shared -static -static-libgcc "-I$MinHook\include" @defs @srcs `
    -o "$out\$name" -luser32 -lgdi32 -lkernel32
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host "built $out\$name ($entry)"
