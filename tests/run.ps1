# Runs every test of one build, in parallel. .\tests\run.ps1 [-Kind c|san|guard|debug|fromasm|baseline|the -Name of one] [-Seed n] [-Fuzz patterns, in each of 6 processes]
param([string]$Kind = 'c', [int]$Seed = 1, [int]$Fuzz = 6000)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
$dir = Join-Path $root "build\$Kind"
$logs = Join-Path $dir 'logs'
New-Item -ItemType Directory -Force $logs | Out-Null

$jobs = @(@('vec', "$dir\vec.exe", ''), @('suite', "$dir\suite.exe", ''), @('features', "$dir\features.exe", ''), @('unit', "$dir\unit.exe", ''))
foreach ($i in 0..3) { $jobs += , @("automata$i", "$dir\automata.exe", "#$i") }
foreach ($i in 0..5) { $jobs += , @("fuzz$i", "$dir\fuzz.exe", "$Fuzz $($Seed * 10 + $i)") }
$py = Get-Command python -ErrorAction SilentlyContinue
if ($py) { foreach ($i in 0..3) { $jobs += , @("python$i", $py.Source, "`"$PSScriptRoot\diff_python.py`" 5000 $($Seed * 10 + $i) `"$dir\rx.exe`"") } }
else { Write-Host 'python not found: skipping the comparison with its re module' }

$jobs = @($jobs | Where-Object { $_[0] -notmatch '^(unit|automata|fuzz|python)' -or (Test-Path "$dir\unit.exe") })     # builds without everything have fewer
$running = foreach ($j in $jobs) {
    $a = @{ FilePath = $j[1]; NoNewWindow = $true; PassThru = $true
            RedirectStandardOutput = "$logs\$($j[0]).txt"; RedirectStandardError = "$logs\$($j[0]).err" }
    if ($j[2]) { $a.ArgumentList = $j[2] }
    $p = Start-Process @a
    $null = $p.Handle               # without this Windows PowerShell loses the exit code
    [pscustomobject]@{ Name = $j[0]; Process = $p; Begin = Get-Date }
}
$failed = 0
foreach ($r in $running) {
    $r.Process.WaitForExit()
    Write-Host ("{0}: {1:n1} s" -f $r.Name, ($r.Process.ExitTime - $r.Begin).TotalSeconds)
    if ($r.Process.ExitCode) { $failed++; Write-Host "FAILED: $($r.Name), exit code $($r.Process.ExitCode)" }
    Get-Content "$logs\$($r.Name).txt" -Tail 30
    Get-Content "$logs\$($r.Name).err" -Tail 10
}
if ($failed) { exit 1 }
Write-Host "all passed ($Kind)"
