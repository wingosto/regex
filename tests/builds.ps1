# Builds with parts left out (src\rx_config.h), and what can be tested of each: tests\builds.ps1 [-Only names]
# Also one with messages, which has everything and so gets every test, and one that must not need the C library.
param([string[]]$Only = @(), [int]$AtOnce = 3)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot
Set-Location $root
$builds = [ordered]@{
    logging = 'RX_WITH_LOGGING=1'; nostd = 'RX_WITH_STD=0'; bare = 'RX_WITH_STD=0,RX_WITH_UNICODE=0,RX_WITH_ENGINES=0,RX_WITH_LOGGING=1'
    nounicode = 'RX_WITH_UNICODE=0'; noengines = 'RX_WITH_ENGINES=0'; onlyperl = 'RX_WITH_UNICODE=0,RX_WITH_UNICODE_PERL=1'
    onlydfa = 'RX_WITH_ENGINES=0,RX_WITH_FULL_DFA=1'; onlylazy = 'RX_WITH_ENGINES=0,RX_WITH_LAZY_DFA=1'
}
foreach ($s in 'UNICODE_AGE', 'UNICODE_BOOL', 'UNICODE_CASE', 'UNICODE_GENCAT', 'UNICODE_PERL', 'UNICODE_SCRIPT', 'UNICODE_SEGMENT',
               'UNICODE_WORD_BOUNDARY', 'LAZY_DFA', 'FULL_DFA', 'ONEPASS', 'BACKTRACK', 'PREFILTER', 'BATCH', 'AVX2', 'SIMD', 'THREADS') { $builds['no_' + $s.ToLower()] = "RX_WITH_$s=0" }
$names = @($builds.Keys | Where-Object { -not $Only.Count -or $_ -in $Only })
New-Item -ItemType Directory -Force build | Out-Null

function Invoke-All([string]$script, [string]$what) {     # {0}: name, {1}: definitions. Returns the names that failed
    $running = @(); $i = 0
    while ($i -lt $names.Count -or $running.Count) {
        while ($i -lt $names.Count -and $running.Count -lt $AtOnce) {
            $n = $names[$i++]
            $a = '-NoProfile -ExecutionPolicy Bypass -Command "' + ($script -f $n, $builds[$n]) + '; exit $LASTEXITCODE"'
            $p = Start-Process powershell -ArgumentList $a -NoNewWindow -PassThru -RedirectStandardOutput "build\$what-$n.log" -RedirectStandardError "build\$what-$n.err"
            $null = $p.Handle
            $running += [pscustomobject]@{ Name = $n; Process = $p }
        }
        $r = $running[0]
        $r.Process.WaitForExit()
        if ($r.Process.ExitCode -or (Select-String "build\$what-$($r.Name).err" -Pattern 'warning:|error:' -Quiet)) { $r.Name; Get-Content "build\$what-$($r.Name).log", "build\$what-$($r.Name).err" | Select-Object -First 25 | Write-Host }
        $running = @($running | Select-Object -Skip 1)
    }
}
$bad = @(Invoke-All '.\build.ps1 -Name {0} -Define {1}' 'build')
$names = @($names | Where-Object { $_ -notin $bad })
$bad += @(Invoke-All '.\tests\run.ps1 -Kind {0} -Fuzz 1500' 'test')
foreach ($n in $names) {
    $o = Get-Content "build\test-$n.log"
    '{0,-24}{1,8:n0} KB  {2}' -f $n, ((Get-Item "build\$n\rx.exe").Length / 1KB), (($o | Select-String '^(suite|features): \d.*(checks|failed)' | ForEach-Object { $_.Line }) -join '; ')
}

# without the C library: no header of it, and nothing but four functions and the three of the port to link to
if ('bare' -in $names -or 'nostd' -in $names) {
    New-Item -ItemType Directory -Force build\freestanding | Out-Null
    foreach ($c in Get-ChildItem src\*.c) {
        # not -nostdinc, as MinGW's stddef.h wants its own system headers; see what is included instead
        & gcc -std=c17 -march=x86-64-v2 -O2 -ffreestanding -Wall -Wextra -DRX_WITH_STD=0 -DRX_WITH_LOGGING=1 -Isrc -MD -MF "build\freestanding\$($c.BaseName).d" -c $c.FullName -o "build\freestanding\$($c.BaseName).o"
        if ($LASTEXITCODE) { $bad += "freestanding $($c.Name)" }
        if (Select-String "build\freestanding\$($c.BaseName).d" -Pattern '[\\/](stdlib|stdio|string|setjmp|malloc)\.h' -Quiet) { $bad += "freestanding $($c.Name): includes the C library" }
    }
    $o = (Get-ChildItem build\freestanding\*.o).FullName
    $have = @(& nm --defined-only -g $o | ForEach-Object { ($_ -split ' ')[-1] })
    $need = @(& nm -u $o | Where-Object { $_ -match ' U ' } | ForEach-Object { ($_.Trim() -split ' ')[-1] } | Sort-Object -Unique | Where-Object { $_ -notin $have })
    "freestanding: needs $($need -join ' ')"
    $extra = @($need | Where-Object { $_ -notin 'memcpy', 'memmove', 'memset', 'memcmp', 'rx_port_malloc', 'rx_port_realloc', 'rx_port_free', '___chkstk_ms' })
    if ($extra.Count) { $bad += "freestanding: $($extra -join ' ')" }
}
if ($bad.Count) { "FAILED: $($bad -join ', ')"; exit 1 }
'all builds passed'
