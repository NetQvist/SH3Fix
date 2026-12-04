# Build SH3Fix's d3d9.dll (a 32-bit Windows DLL) from Sh3Fix\*.c.
#
# Requirements (portable, no install needed):
#   - llvm-mingw (any recent release with the i686 target), e.g. llvm-mingw-20261020-msvcrt-x86_64
#     https://github.com/mstorsjo/llvm-mingw/releases
#   - MinHook 1.3.4 source, https://github.com/TsudaKageyu/minhook/releases/tag/v1.3.4
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -LlvmMingw <llvm-mingw folder> -MinHook <minhook folder>
# Output: .\out\d3d9.dll
param(
    [Parameter(Mandatory = $true)][string]$LlvmMingw,
    [Parameter(Mandatory = $true)][string]$MinHook
)
$ErrorActionPreference = "Stop"
$env:PATH = "$LlvmMingw\bin;$env:PATH"
$out = Join-Path $PSScriptRoot "out"
New-Item -ItemType Directory -Force $out | Out-Null
$srcs = @(Get-ChildItem "$PSScriptRoot\Sh3Fix\*.c" | ForEach-Object FullName) + @("$PSScriptRoot\Sh3Fix\d3d9.def",
          "$MinHook\src\buffer.c", "$MinHook\src\hook.c", "$MinHook\src\trampoline.c", "$MinHook\src\hde\hde32.c")
& i686-w64-mingw32-clang -O2 -Wall -Wno-unused-function -shared -static -static-libgcc "-I$MinHook\include" @srcs `
    -o "$out\d3d9.dll" -luser32 -lgdi32 -lkernel32
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Host "built $out\d3d9.dll"
