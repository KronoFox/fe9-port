# <mods>\<name>\code\*.c, *.cpp -> <mods>\<name>\code.dll (docs/port/MODDING.md). Exit code 1 if a mod does not build.
param([Parameter(ValueFromRemainingArguments)][string[]]$Words = '*')
$Name = $Words -join ' '   # a name with spaces also without quotes
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$port = "$root\build\port-gfx"
$mods = if ($env:FE9_MODS_DIR) { $env:FE9_MODS_DIR } elseif ($env:FE9_USER_DIR) { "$env:FE9_USER_DIR\mods" } else { "$root\data\mods" }
if (-not (Test-Path "$port\libfe9_host.dll.a")) { Write-Host 'Build the game first: build.cmd'; exit 1 }

# the game's own rules for its data: unsigned char, wrapping numbers, no strict aliasing, 32-bit pointers (PTR32)
$flags = '-O2', '-g', '-Wall', '-funsigned-char', '-fwrapv', '-fno-strict-aliasing', '-fms-extensions', '-mavx', '-mfma',
         "-I$root\port\include"
$link = '-shared', '-static', '-Wl,--exclude-all-symbols', "$port\libfe9_host.dll.a", "$port\hostgen\fe9_data.s"

$found = @(Get-ChildItem -Directory $mods -ErrorAction SilentlyContinue | Where-Object { $_.Name -like $Name -and (Test-Path -LiteralPath "$($_.FullName)\code") })
if (-not $found) { Write-Host "No mod with a code folder: $mods\$Name"; exit 1 }
$failed = 0
foreach ($mod in $found) {
    $objs = @()
    $ok = $true
    $tmp = Join-Path $port "mods\$($mod.Name)"
    New-Item -ItemType Directory -Force $tmp | Out-Null
    foreach ($src in Get-ChildItem -LiteralPath "$($mod.FullName)\code" -File | Where-Object { $_.Extension -in '.c', '.cpp' }) {
        $obj = "$tmp\$($src.Name).o"
        if ($src.Extension -eq '.c') { & clang -std=gnu11 @flags -c $src.FullName -o $obj } else { & clang++ -std=gnu++17 @flags -c $src.FullName -o $obj }
        if ($LASTEXITCODE) { $ok = $false }
        $objs += $obj
    }
    if ($ok -and $objs) {
        & clang++ @objs @link -o "$tmp\code.dll"
        $ok = $LASTEXITCODE -eq 0
        if ($ok) {
            try { Copy-Item -LiteralPath "$tmp\code.dll" "$($mod.FullName)\code.dll" -ErrorAction Stop }
            catch { Write-Host "$($mod.Name): close the game first, it is using code.dll"; $ok = $false }
        }
    }
    if ($ok) { Write-Host "$($mod.Name): ok" } else { Write-Host "$($mod.Name): not built"; $failed = 1 }
}
exit $failed
