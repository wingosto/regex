# Builds both sides and compares them. Needs Rust and Python. Usage: run.ps1 [-Seed n] [-Scale n] [-Show n]
# [-Upstream dir]: a checkout of rust-lang/regex to use rather than the released crates. Those have the tables
# of Unicode 16, and ours are of Unicode 18, which shows up as differences.
param([int]$Seed = 1, [int]$Scale = 1, [int]$Show = 3, [string]$Upstream = '', [string[]]$Kinds = @('grammar', 'grammar', 'grammar', 'soup', 'mutate', 'mutate', 'props', 'props', 'escape', 'debug'))
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$out = "$root\build\rust"
New-Item -ItemType Directory -Force "$out\work" | Out-Null
$env:CARGO_TARGET_DIR = $out; $env:RUSTFLAGS = '-C target-cpu=x86-64-v2'; $env:SHOW = $Show; $env:PYTHONIOENCODING = 'utf-8'
$manifest = "$PSScriptRoot\Cargo.toml"
if ($Upstream) {                 # in a copy, so that the lock file here stays as it is
    $dir = (Resolve-Path $Upstream).Path.Replace('\', '/')
    New-Item -ItemType Directory -Force "$out\up" | Out-Null
    Copy-Item -Recurse -Force "$PSScriptRoot\src" "$out\up"
    $patch = "`n[patch.crates-io]`nregex = { path = '$dir' }`nregex-automata = { path = '$dir/regex-automata' }`nregex-syntax = { path = '$dir/regex-syntax' }`n"
    [IO.File]::WriteAllText("$out\up\Cargo.toml", [IO.File]::ReadAllText($manifest) + $patch)
    $manifest = "$out\up\Cargo.toml"; $env:CARGO_TARGET_DIR = "$out\up\target"
}
& "$HOME\.cargo\bin\cargo.exe" build --release --quiet --manifest-path $manifest; if ($LASTEXITCODE) { exit 1 }
& gcc -std=c17 -march=x86-64-v2 -O2 -Wall -Wextra "-I$root\src" "$PSScriptRoot\answers.c" @((Get-ChildItem "$root\src\*.c").FullName) -o "$out\answers_c.exe"; if ($LASTEXITCODE) { exit 1 }
$count = @{grammar = 3000; soup = 15000; mutate = 6000; props = 2; escape = 20000; debug = 20000}
$k = 0; $props = 0
$parts = foreach ($kind in $Kinds) {
    $s = if ($kind -eq 'props') { ($props++) } else { $Seed * 100 + $k }
    $n = if ($kind -eq 'props') { 2 } else { $count[$kind] * $Scale }
    $p = Start-Process python -ArgumentList "`"$PSScriptRoot\cases.py`" $kind $n $s `"$out\answers_c.exe`" `"$env:CARGO_TARGET_DIR\release\answers.exe`" `"$out\work`"" -NoNewWindow -PassThru -RedirectStandardOutput "$out\part$k.log" -RedirectStandardError "$out\part$k.err"
    $null = $p.Handle; $k++; $p
}
$bad = 0
for ($i = 0; $i -lt $k; $i++) { $parts[$i].WaitForExit(); if ($parts[$i].ExitCode) { $bad++ }; Get-Content -Encoding utf8 "$out\part$i.log", "$out\part$i.err" }
if ($bad) { "$bad of $k parts found differences"; exit 1 } else { "no differences" }