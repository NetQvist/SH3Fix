# Build the 32-bit d3d9.dll proxy once per game profile. SH3Fix replaces SH3 Enhancer.
#
# Profiles: one settings file per game in ..\profiles\<name>.ini (oae, gwx, stock). Each holds a header comment and the
# keys that differ from the reference settings in Sh3Fix\sh3fix.ini; the build writes the merged sh3fix.ini next to
# that profile's d3d9.dll. Files in ..\profiles\<name>\ (the OAE build's README.txt and CHECKLIST.txt) are copied
# into that build's output. The binary is the same code for every profile; only its log line names the profile.
#
# Requirements (portable, no install needed):
#   - llvm-mingw (any recent release with the i686 target), e.g. llvm-mingw-20261020-msvcrt-x86_64
#     https://github.com/mstorsjo/llvm-mingw/releases
#   - MinHook 1.3.4 source, https://github.com/TsudaKageyu/minhook/releases/tag/v1.3.4
#
# Usage:
#   & ./build.ps1 -LlvmMingw <llvm-mingw folder> -MinHook <minhook folder> [-Profile oae,gwx,stock]
# Output: .\out\<profile>\d3d9.dll and .\out\<profile>\sh3fix.ini for each profile (default: all of them).
#   -Profile dev: .\out\dev\d3d9.dll with the reference sh3fix.ini unchanged (the tests use it).
param(
    [Parameter(Mandatory = $true)][string]$LlvmMingw,
    [Parameter(Mandatory = $true)][string]$MinHook,
    [string[]]$Profile
)
$ErrorActionPreference = "Stop"
$env:PATH = "$LlvmMingw\bin;$env:PATH"
$profileDir = Join-Path (Split-Path $PSScriptRoot -Parent) "profiles"
$known = @(Get-ChildItem -LiteralPath $profileDir -Filter "*.ini" | ForEach-Object BaseName)
if (-not $Profile) { $Profile = $known }
$baseIni = Join-Path $PSScriptRoot "Sh3Fix\sh3fix.ini"

# Reference settings with a profile's overrides: the profile's header replaces the reference header (the comment lines
# before the first section); every override key must already exist in its section of the reference file.
function Merge-Ini([string]$Base, [string]$Overrides) {
    $lines = [Collections.Generic.List[string]]@(Get-Content -LiteralPath $Base)
    $first = 0
    while ($first -lt $lines.Count -and -not $lines[$first].StartsWith("[")) { $first++ }
    $header = @(); $section = $null
    foreach ($o in Get-Content -LiteralPath $Overrides) {
        if ($o -match '^\s*$') { continue }
        if ($o.StartsWith(";")) { if (-not $section) { $header += $o }; continue }
        if ($o -match '^\[(.+)\]$') { $section = $Matches[1]; continue }
        if ($o -notmatch '^([^=;\s]+)=(.*)$') { throw "${Overrides}: unreadable line '$o'" }
        if (-not $section) { throw "${Overrides}: '$o' before any [section]" }
        $key = $Matches[1]; $value = $Matches[2]; $cur = $null; $hit = -1
        for ($i = $first; $i -lt $lines.Count; $i++) {
            if ($lines[$i] -match '^\[(.+)\]$') { $cur = $Matches[1]; continue }
            if ($cur -eq $section -and $lines[$i].StartsWith("$key=")) { $hit = $i; break }
        }
        if ($hit -lt 0) { throw "${Overrides}: [$section] $key is not in $Base" }
        $lines[$hit] = "$key=$value"
    }
    if (-not $header.Count) { throw "${Overrides}: no header comment" }
    $merged = @($header) + @($lines | Select-Object -Skip $first)
    foreach ($l in $merged) { if ($l -match '[^\x00-\x7f]') { throw "non-ASCII text in the merged ini: '$l'" } }
    return $merged
}

$srcs = @(Get-ChildItem "$PSScriptRoot\Sh3Fix\*.c" | ForEach-Object FullName) +
        @("$MinHook\src\buffer.c", "$MinHook\src\hook.c", "$MinHook\src\trampoline.c", "$MinHook\src\hde\hde32.c")
foreach ($p in $Profile) {
    if ($p -ne "dev" -and $known -notcontains $p) { throw "unknown profile '$p' (known: dev, $($known -join ', '))" }
    $out = Join-Path $PSScriptRoot "out\$p"
    New-Item -ItemType Directory -Force $out | Out-Null
    & i686-w64-mingw32-clang -O2 -Wall -Wno-unused-function -shared -static -static-libgcc "-I$MinHook\include" `
        "-DSH3FIX_PROFILE_NAME=$p" @srcs "$PSScriptRoot\Sh3Fix\d3d9.def" -o "$out\d3d9.dll" -luser32 -lgdi32 -lkernel32
    if ($LASTEXITCODE -ne 0) { throw "build failed ($p)" }
    if ($p -eq "dev") { $ini = @(Get-Content -LiteralPath $baseIni) }
    else { $ini = Merge-Ini $baseIni (Join-Path $profileDir "$p.ini") }
    [IO.File]::WriteAllText((Join-Path $out "sh3fix.ini"), (($ini -join "`r`n") + "`r`n"), [Text.Encoding]::ASCII)
    # Build-specific files (profiles\<name>\, e.g. the OAE README.txt and CHECKLIST.txt), copied as they are
    $extra = Join-Path $profileDir $p
    if ($p -ne "dev" -and (Test-Path -LiteralPath $extra)) {
        foreach ($x in Get-ChildItem -LiteralPath $extra -File) {
            if ($x.Name -in @("d3d9.dll", "sh3fix.ini", "sh3fix.act")) { throw "${extra}: reserved file $($x.Name)" }
            Copy-Item -LiteralPath $x.FullName -Destination $out
        }
    }
    # Replacement shaders, used only with [Shaders] Custom=1
    $shaders = Join-Path $out "Shaders"
    New-Item -ItemType Directory -Force $shaders | Out-Null
    Copy-Item -Path (Join-Path (Split-Path $PSScriptRoot -Parent) "shaders\water\*") -Destination $shaders
    # Keep an upgraded package from loading both versions of SH3Fix.
    $old = Join-Path $out "sh3fix.act"
    if (Test-Path -LiteralPath $old -PathType Leaf) { Remove-Item -LiteralPath $old }
    Write-Host "built $out\d3d9.dll and sh3fix.ini ($p)"
}
