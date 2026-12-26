param(
    [switch]$Debug,
    [switch]$Sanitize,      # trap on undefined behaviour (MinGW has no libubsan, so trap, not report)
    [switch]$Guard,         # every allocation ends at an inaccessible page: tests\guard.c
    [switch]$EmitAsm,       # also write the compiler baseline to build\asm\*.s (../PIPELINE.md stage 1)
    [switch]$FromAsm,       # use hand-tuned asm\*.s wherever one exists
    [switch]$FromBaseline,  # use the untouched build\asm\*.s: the stage 1 round-trip gate
    [string]$Name = '',     # with -Define: what to call it; it goes to build\<name>
    [string[]]$Define = @() # switches of src\rx_config.h, as RX_WITH_UNICODE_AGE=0,RX_WITH_LOGGING=1
)
$ErrorActionPreference = 'Stop'
Set-Location $PSScriptRoot
if ([bool]$Name -ne [bool]$Define.Count) { throw '-Name and -Define go together' }
if ($Name -in 'c', 'san', 'guard', 'debug', 'fromasm', 'baseline', 'asm', 'rust') { throw "$Name is the name of something else" }

# Each kind of build has its own directory, so they can be built and tested at the same time. Only
# the plain build and -FromAsm write bin\, the products.
$kind = if ($Guard) { 'guard' } elseif ($Sanitize) { 'san' } elseif ($Debug) { 'debug' } elseif ($FromAsm) { 'fromasm' } elseif ($FromBaseline) { 'baseline' } else { 'c' }
if ($Name) { if ($kind -ne 'c') { throw '-Name is for plain builds' }; $kind = $Name }
$out = "build\$kind"
New-Item -ItemType Directory -Force $out, build\asm, bin | Out-Null

$flags = @('-std=c17', '-march=x86-64-v2', '-fno-math-errno', '-Wall', '-Wextra', '-Wpedantic', '-Wconversion',
           '-Wshadow', '-Wcast-qual', '-Wundef', '-Isrc')
$flags += @($Define | ForEach-Object { "-D$_" })
[string[]]$opt = if ($Debug) { @('-O0', '-g') } else { @('-O2') }
# typed: a one-element array would collapse to a string, and splat one character at a time
if ($Sanitize) { $flags += @('-fsanitize=undefined', '-fsanitize=bounds-strict', '-fsanitize-trap=all', '-fno-omit-frame-pointer', '-g') }
# LTO only for the C build: assembly has nothing to offer it, and the baseline must match what gets tuned
[string[]]$lto = if ($kind -eq 'c') { @('-flto', '-flto-partition=none') } else { @() }
[string[]]$strip = if ($kind -in 'c', 'fromasm') { @('-s') } else { @() }

[string[]]$guardobj = @()
if ($Guard) {
    & gcc @flags -O2 -g -c tests\guard.c -o "$out\guard.o"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    $guardobj = @("$out\guard.o")
    $flags += @('-g', '-fstack-protector-strong', '-include', 'tests\guard.h')      # and arrays on the stack
}

$modules = @('unicode_tables', 'word_tables', 'unicode', 'parse', 'syntax', 'literal', 'nfa', 'prefilter', 'batch', 'pikevm',
             'captures', 'dfa', 'table', 'automata', 'strategy', 'util', 'team', 'regex')
# Runs gcc once per argument list, a few at a time.
function Invoke-Gcc([object[]]$lists) {
    $slots = [Math]::Max(2, [int]([Environment]::ProcessorCount / 2)); $running = @(); $i = 0; $bad = 0
    while ($i -lt $lists.Count -or $running.Count) {
        while ($i -lt $lists.Count -and $running.Count -lt $slots) {
            $list = @($lists[$i++] | Where-Object { $_ })       # an empty option list arrives as a null
            $p = Start-Process gcc -ArgumentList $list -NoNewWindow -PassThru
            $null = $p.Handle           # without this Windows PowerShell loses the exit code
            $running += $p
        }
        $running[0].WaitForExit()
        if ($running[0].ExitCode) { $bad++ }
        $running = @($running | Select-Object -Skip 1)
    }
    if ($bad) { Write-Host "$bad gcc commands failed"; exit 1 }
}

$objs = @() + $guardobj
[string[]]$tests = 'vec', 'suite', 'features'
if (-not ($Define -match '=0$')) { $tests += 'unit', 'automata', 'fuzz', 'bench', 'cores' }      # these need everything
if ($Define -contains 'RX_WITH_STD=0') {
    & gcc @flags -O2 -c tests\port.c -o "$out\port.o"
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    $objs += "$out\port.o"
}
$todo = @()
foreach ($m in $modules) {
    $src = "src\$m.c"
    if ($FromAsm -and (Test-Path "asm\$m.s")) { $src = "asm\$m.s" }
    if ($FromBaseline -and $m -notin 'unicode_tables', 'word_tables') { $src = "build\asm\$m.s" }
    $todo += , ($flags + $opt + $lto + @('-c', $src, '-o', "$out\$m.o"))
    $objs += "$out\$m.o"
    if ($EmitAsm -and $m -notin 'unicode_tables', 'word_tables') {        # tables are data: nothing to tune
        $todo += , ($flags + $opt + @('-S', '-masm=intel', "src\$m.c", '-o', "build\asm\$m.s"))
    }
}
Invoke-Gcc $todo
$todo = @()
foreach ($t in $tests) { $todo += , ($flags + $opt + $lto + @("tests\$t.c") + $objs + @('-o', "$out\$t.exe")) }
$todo += , ($flags + $opt + $lto + $strip + @('-municode', 'src\tools\rx.c') + $objs + @('-o', "$out\rx.exe"))
Invoke-Gcc $todo
if ($kind -in 'c', 'fromasm') { Copy-Item "$out\rx.exe" bin\rx.exe -Force }
Write-Host "built $out ($kind)"
