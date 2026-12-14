# Run before starting Cryostasis or while it is running. Never launches the game.
# The two CSV-format .log files stay local. -SelfTest samples this shell only.
[CmdletBinding()]
param([switch]$SelfTest, [ValidateRange(1, 7200)][int]$Seconds = 1200)
$ErrorActionPreference = 'Stop'
$gameRoot = Split-Path $PSScriptRoot -Parent
$timeline = Join-Path $gameRoot 'PhysXFluidFix.log'
$inv = [Globalization.CultureInfo]::InvariantCulture
# Windows PowerShell needs this switch. Newer PowerShell omits type info by default.
$csvOptions = @{}
if ($PSVersionTable.PSVersion.Major -lt 6) { $csvOptions.NoTypeInformation = $true }

function Get-ThreadTimes($Process) {
    $times = @{}
    $Process.Refresh()
    foreach ($thread in $Process.Threads) {
        try { $times[$thread.Id] = $thread.TotalProcessorTime.TotalMilliseconds }
        catch { continue } # short-lived thread
    }
    return $times
}

function Get-HottestThread($Before, $After, $ElapsedMs) {
    $max = $null
    foreach ($id in $After.Keys) {
        if (!$Before.ContainsKey($id)) { continue }
        $delta = $After[$id] - $Before[$id]
        if ($delta -ge 0 -and ($null -eq $max -or $delta -gt $max)) { $max = $delta }
    }
    if ($null -ne $max -and $ElapsedMs -gt 0) {
        return [Math]::Round([Math]::Min(100.0, 100.0 * $max / $ElapsedMs), 1)
    }
}

function Get-GameGpu($Samples, $GameId) {
    $values = @{}
    foreach ($sample in $Samples) {
        if ($sample.InstanceName -notlike "pid_${GameId}_*" -or $sample.Status -notin 0,1) { continue }
        $pct = [double]$sample.CookedValue
        if (!($pct -ge 0 -and $pct -le 100.1)) { continue }
        $type = if ($sample.InstanceName -match '_engtype_3D($|_)') { 'ThreeD' }
                elseif ($sample.InstanceName -match '_engtype_(Compute|Cuda)') { 'Compute' }
                else { 'Other' }
        if (!$values.ContainsKey($type) -or $pct -gt $values[$type]) { $values[$type] = $pct }
    }
    return $values
}

function Join-GameSamples($Lines, $Rows, $Start) {
    foreach ($line in $Lines) {
        if ($line -notmatch '^(.{19})\s+timeline: ([\d.]+) fps \(worst frame (\d+) ms\).*simulate ([\d.]+) ms, fetchResults ([\d.]+) ms .*fluids GPU (\d+) CPU (\d+)') { continue }
        $m = $Matches
        $end = [datetime]::ParseExact($m[1], 'yyyy-MM-dd HH:mm:ss', $inv)
        if ($end -lt $Start) { continue }
        # PhysX timestamps have 1 s precision. Use a trailing 10 s window,
        # excluding stale rows from pauses or a previously loaded level.
        $near = @($Rows | Where-Object { $_.Time -gt $end.AddSeconds(-9) -and $_.Time -le $end.AddSeconds(1) })
        if (!$near.Count) { continue }
        $row = [ordered]@{
            Time=$m[1]; SimCallsPerSec=$m[2]; WorstGapMs=$m[3]; SimMs=$m[4]; FetchMs=$m[5]
            GpuFluids=$m[6]; CpuFluids=$m[7]; Samples=$near.Count
        }
        foreach ($column in 'HotThreadPct','ThreeD','Compute','Other') {
            $usable = @($near | Where-Object { $null -ne $_.$column })
            $row[$column] = if ($usable.Count) {
                [Math]::Round(($usable | Measure-Object -Property $column -Average).Average, 1)
            }
        }
        [pscustomobject]$row
    }
}

if ($SelfTest) {
    $check = Get-GameGpu @(
        @{InstanceName='pid_12_engtype_3D';Status=0;CookedValue=34},
        @{InstanceName='pid_12_engtype_3D';Status=1;CookedValue=51},
        @{InstanceName='pid_123_engtype_3D';Status=0;CookedValue=93},
        @{InstanceName='pid_12_engtype_Compute_0';Status=0;CookedValue=15}
    ) 12
    if ($check.ThreeD -ne 51 -or $check.Compute -ne 15 -or $null -ne $check.Other) { throw 'GPU grouping failed' }
    if ((Get-HottestThread @{1=100;2=150} @{1=250;2=950} 1000) -ne 80) { throw 'Thread timing failed' }
    $testLine = '2026-12-13 21:48:21    timeline: 40.8 fps (worst frame 34 ms), 1.47 PhysX steps/frame, per frame: simulate 0.03 ms, fetchResults 0.03 ms (worst 0 ms), fluids GPU 5 CPU 0, memory 1776 MB used'
    $testRow = [pscustomobject]@{Time=[datetime]'2026-12-13 21:48:16'; HotThreadPct=75; ThreeD=30}
    $joined = @(Join-GameSamples @($testLine) @($testRow) ([datetime]::MinValue))
    if ($joined.Count -ne 1 -or $joined[0].ThreeD -ne 30 -or $joined[0].GpuFluids -ne 5) { throw 'Log matching failed' }
    Write-Host 'Grouping, thread deltas and log matching passed.'
    $target = Get-Process -Id $PID
    $Seconds = 3
} else {
    Write-Host 'Waiting for Cryostasis. Start the game normally. Ctrl+C stops sampling.'
    do {
        $target = Get-Process -Name Cryostasis -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -eq (Join-Path $gameRoot 'Cryostasis.exe') } | Select-Object -First 1
        if (!$target) { Start-Sleep -Seconds 1 }
    } until ($target)
}
$start = Get-Date
$prefix = Join-Path $PSScriptRoot ("Performance-{0:yyyyMMdd-HHmmss}-{1}" -f $start,$PID)
$rows = [Collections.Generic.List[object]]::new()
$watch = [Diagnostics.Stopwatch]::StartNew()
$before = Get-ThreadTimes $target
$last = $watch.Elapsed.TotalMilliseconds
$warned = $false
try {
    while (!$target.HasExited -and $watch.Elapsed.TotalSeconds -lt $Seconds) {
        $gpu = @{}
        try {
            $sample = Get-Counter -Counter '\GPU Engine(*)\Utilization Percentage' -MaxSamples 1 -ErrorAction SilentlyContinue
            if ($sample.CounterSamples.Count) {
                $gpu = Get-GameGpu $sample.CounterSamples $target.Id
                if ($SelfTest) { Write-Host "Windows GPU counter instances: $($sample.CounterSamples.Count)" }
            } elseif (!$warned) { Write-Warning 'GPU counters unavailable. Missing readings are blank.'; $warned = $true }
        } catch {
            if (!$warned) { Write-Warning $_.Exception.Message; $warned = $true }
        }
        $delay = 1000 - ($watch.Elapsed.TotalMilliseconds - $last)
        if ($delay -gt 1) { Start-Sleep -Milliseconds ([int]$delay) }
        if ($target.HasExited) { break }
        $after = Get-ThreadTimes $target
        $now = $watch.Elapsed.TotalMilliseconds
        $row = [pscustomobject]@{
            Time=Get-Date; HotThreadPct=Get-HottestThread $before $after ($now - $last)
            ThreeD=$gpu.ThreeD; Compute=$gpu.Compute; Other=$gpu.Other
        }
        $before = $after
        $last = $now
        $rows.Add($row)
        if (!$SelfTest) {
            $row | Select-Object @{Name='Time';Expression={$_.Time.ToString('yyyy-MM-dd HH:mm:ss.fff')}},HotThreadPct,ThreeD,Compute,Other |
                Export-Csv @csvOptions -Append -LiteralPath "$prefix-raw.log"
        }
    }
} finally {
    if ($SelfTest) { $rows | Format-Table }
    elseif ($rows.Count) {
        Write-Host "Raw samples saved to $prefix-raw.log"
        if (Test-Path -LiteralPath $timeline) {
            $joined = @(Join-GameSamples (Get-Content -LiteralPath $timeline) $rows $start)
            if ($joined.Count) {
                $joined | Export-Csv @csvOptions -LiteralPath "$prefix-joined.log"
                Write-Host "Matched samples saved to $prefix-joined.log"
            } else { Write-Warning 'No matching PhysX timeline intervals.' }
        }
    }
}
