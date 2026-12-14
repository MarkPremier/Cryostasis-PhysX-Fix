# Read the engine's accumulated performance counters once per second.
# No DLL installation, game launch, config edits or timer requests.
[CmdletBinding()]
param([switch]$SelfTest, [switch]$Chronos, [switch]$CheckRC9, [switch]$CheckRC10, [ValidateRange(1, 7200)][int]$Seconds = 1200,
      [ValidateRange(0, 86400)][int]$WaitSeconds = 0)
$ErrorActionPreference = 'Stop'
if ($CheckRC9 -and !($SelfTest -and $Chronos)) { throw 'CheckRC9 is only for the offline Chronos self-test.' }
if ($CheckRC10 -and !($SelfTest -and $Chronos -and !$CheckRC9)) { throw 'CheckRC10 requires the offline Chronos self-test alone.' }
$game = Join-Path (Split-Path -Parent $PSScriptRoot) 'Cryostasis.exe'
$expected = 'CFB8A6115777D84D1775E7D9B4805D7E42CD9AFB67C5E6A5AD1E6343FD8DBE65'
if ((Get-FileHash -LiteralPath $game -Algorithm SHA256).Hash -ne $expected) {
    throw 'Engine timer layout has not been verified for this executable.'
}
if ($Chronos) {
    $proxy = Join-Path (Split-Path -Parent $game) 'PhysXLoader.dll'
    if ($CheckRC9) { $proxy = Join-Path $PSScriptRoot 'PhysXLoader-1.3.1-rc9-fx.dll' }
    if ($CheckRC10) { $proxy = Join-Path $PSScriptRoot 'PhysXLoader-1.3.1-rc10.dll' }
    $verifiedProxies = @{
        'E1F267EA6AAB43CB01109445AEB17A971185316EA2E4B842F38DA5C256C0432E' = '1.3.0'
        '6AA3CA7826E981BB566FB91BC7664088ADB6AAFBF066BB42F0B7FBBA72B9772F' = '1.3.1-cap60'
        '286D5160227E56E6E8546577D879D2E656DFC117DC3704226AEF934CD3565D67' = '1.3.1-sparks1'
        '33B66F2F0E2C25404CA8E67A0049B76E10E63B0E6FC0122393C6A1A06A193AF8' = '1.3.1-rc1'
        'E9D74F04E0BE3111151CE1B02902CF348FC50F467E57144156A65076C4C783E2' = '1.3.1-rc2'
        '700A6749FA0DD198CE673629CC5839242D91CCDEB82284031B90A403E392440B' = '1.3.1-rc3'
        '302E2EDA13404E4EB1CF22C3FC2DAD4FB9E285EA894A679A5F2A464A00EF5524' = '1.3.1-rc4'
        '6A0048C12259465C5961BCEBF80BEDD81655A309478918F9BF35D0B0512A4FBC' = '1.3.1-rc5'
        '9776F031B9649BD14F17D9DEA361C416CA56BFAB62988FD53FB8FBF6D4B08151' = '1.3.1-rc6'
        '96F6AEE292C40A28FD95E0591A34FA507BB02CB942FE8C04FF0258A5FC1EFF52' = '1.3.1-rc7'
        'CD5826F7864A4A5AED29872D7443A2496B8F71EEF7E549902B2906B93B6D567C' = '1.3.1-rc8'
        'BE979244E9541D7881CA66577060F12D84E2FF61FB97D0B321BD7FF974E506CE' = '1.3.1-rc9'
        '396E2E9CDD87C91080AC43AA668566B6F144BC3CC29C87E7054EB8A15AF44EFE' = '1.3.1-rc9-fx'
        'E315841D1468E06C13D7093BAF23B8606624D6602292ED6D14ACC592E37F3E2C' = '1.3.1-rc10-trial'
        'FFA0DC8653CD74BC7D9328D6D223168BD11EE04D9FE586E12A8570323001B92D' = '1.3.1-rc10'
    }
    $proxyHash = (Get-FileHash -LiteralPath $proxy -Algorithm SHA256).Hash
    if (!$verifiedProxies.ContainsKey($proxyHash)) {
        throw 'Chronos counters have not been verified for this proxy.'
    }
    Write-Host "Verified Chronos counter layout for $($verifiedProxies[$proxyHash])."
    $dataRva = switch ($verifiedProxies[$proxyHash]) {
        '1.3.1-rc7' { 0x23000 }
        '1.3.1-rc8' { 0x24000 }
        '1.3.1-rc9' { 0x24000 }
        '1.3.1-rc9-fx' { 0x24000 }
        '1.3.1-rc10-trial' { 0x24000 }
        '1.3.1-rc10' { 0x28000 }
        '1.3.1-rc6' { 0x23000 }
        '1.3.1-rc5' { 0x23000 }
        '1.3.1-rc4' { 0x22000 }
        '1.3.1-rc3' { 0x21000 }
        '1.3.1-rc2' { 0x20000 }
        '1.3.1-rc1' { 0x20000 }
        '1.3.1-sparks1' { 0x20000 }
        default { 0x1f000 }
    }
    $sparkCounters = $dataRva -ge 0x20000
    $costTrace = $verifiedProxies[$proxyHash] -in '1.3.1-rc6', '1.3.1-rc7', '1.3.1-rc8', '1.3.1-rc9', '1.3.1-rc9-fx', '1.3.1-rc10-trial', '1.3.1-rc10'
}

# This fixed-base build increments its frame counter at 0x51a864. The
# d.showstats overlay uses the same timers, but also resets them when active.
# Keep the overlay off. Child timings overlap their parents and must not be added.
$timers = [ordered]@{
    LoopMs = 0x0877c61c
    ProcessMs = 0x0877c620
    SleepMs = 0x0877c624
    RenderMs = 0x0877c568
    ShowMs = 0x0877c694
    EngineWaitMs = 0x0877c5c0
    FetchMs = 0x0877c5bc
    EmittersMs = 0x0877c604
    GameplayMs = 0x0877c5dc
}
$first = 0x0877c524
if (-not ('CryostasisTimers' -as [type])) {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
public static class CryostasisTimers {
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern SafeProcessHandle OpenProcess(uint rights, bool inherit, int pid);
    [DllImport("kernel32.dll", SetLastError=true)]
    static extern bool ReadProcessMemory(SafeProcessHandle h, IntPtr address,
        [Out] byte[] buffer, UIntPtr size, out UIntPtr read);
    public static SafeProcessHandle Open(int gameId) {
        SafeProcessHandle handle = OpenProcess(0x10, false, gameId); // PROCESS_VM_READ
        if (handle.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
        return handle;
    }
    static byte[] Read(SafeProcessHandle game, uint address, int length) {
        byte[] buf = new byte[length];
        UIntPtr count;
        IntPtr p = IntPtr.Size == 4 ? new IntPtr(unchecked((int)address)) : new IntPtr((long)address);
        if (!ReadProcessMemory(game, p, buf,
               (UIntPtr)buf.Length, out count) || count.ToUInt64() != (ulong)buf.Length)
            throw new Win32Exception(Marshal.GetLastWin32Error());
        return buf;
    }
    public static byte[] Snapshot(SafeProcessHandle game) {
        return Read(game, 0x0877c524, 0x178);
    }
    // The engine can fall back to DirectX 9 after reading a Shader Model 4 config.
    public static string Renderer(SafeProcessHandle game) {
        byte[] mode = Read(game, 0x006d972c, 8);
        return String.Format("DirectX {0}, Shader Model {1}",
            BitConverter.ToUInt32(mode, 0), BitConverter.ToUInt32(mode, 4));
    }
    // RC6 onward. The game publishes complete rows in a 64-entry scene buffer.
    // Keep the last sequence per scene and recheck the scene after each copy.
    public class Costs {
        const int capacity = 64, bytes = 80;
        uint key, last;
        public long Lost, Written;
        public string DecodeBuffer(byte[] buf, long elapsed) {
            uint scene = BitConverter.ToUInt32(buf,0), top = BitConverter.ToUInt32(buf,4);
            if (top == 0) return "";
            if (key != scene) { key = scene; last = 0; }
            if (top <= last) return "";
            if (top - last > capacity) {
                Lost += top - last - capacity;
                last = top - capacity;
            }
            var output = new System.Text.StringBuilder();
            while (last < top) {
                int offset = 8 + (int)(last % capacity) * bytes;
                if (BitConverter.ToUInt32(buf,offset) != last+1 ||
                    BitConverter.ToUInt32(buf,offset+bytes-4) != last+1) break;
                output.Append(elapsed).Append(',').Append(scene);
                for (int i=0; i<bytes-4; i+=4)
                    output.Append(',').Append(BitConverter.ToUInt32(buf,offset+i));
                output.AppendLine();
                ++last;
                ++Written;
            }
            return output.ToString();
        }
        public string Poll(SafeProcessHandle game, IntPtr module, uint dataRva, long elapsed) {
            uint head = unchecked((uint)module.ToInt64()) + dataRva + 0xc7c;
            try {
                uint scene = BitConverter.ToUInt32(Read(game,head,4),0);
                if (scene < 0x10000 || scene >= 0xffff0000) return "";
                byte[] buf = Read(game,scene+0x538,8+capacity*bytes);
                if (BitConverter.ToUInt32(buf,4)==0 || scene != BitConverter.ToUInt32(Read(game,head,4),0))
                    return "";
                byte[] check = Read(game,scene+0x538,8);
                if (BitConverter.ToUInt32(check,0)!=BitConverter.ToUInt32(buf,0) ||
                    BitConverter.ToUInt32(check,4)!=BitConverter.ToUInt32(buf,4)) return "";
                return DecodeBuffer(buf,elapsed);
            } catch (Win32Exception) { return ""; } // scene unloaded during snapshot
        }
    }
    // Verified DLLs only. Sample the proxy's existing scene summary fields and
    // zero/invalid viscosity counter. Never follow pointers into PhysX.
    public static string Decode(byte[] timers, uint invalid, byte[] stats) {
        string prefix = String.Format(System.Globalization.CultureInfo.InvariantCulture,
            "{0},{1:R},{2:R},{3:R},{4:R},{5:R},{6}", BitConverter.ToUInt32(timers,0),
            BitConverter.ToSingle(timers,0x98), BitConverter.ToSingle(timers,0x100),
            BitConverter.ToSingle(timers,0xe0), BitConverter.ToSingle(timers,0xfc),
            BitConverter.ToSingle(timers,0x44), invalid);
        if (stats == null) return prefix + ",,,,,";
        return prefix + String.Format(",{0},{1},{2},{3},{4}",
            BitConverter.ToUInt32(stats,28), BitConverter.ToUInt32(stats,0),
            BitConverter.ToUInt32(stats,4), BitConverter.ToUInt32(stats,8),
            BitConverter.ToUInt32(stats,20));
    }
    public static string SparkCounts(byte[] counts) {
        if (counts == null) return ",,,";
        return String.Format(",{0},{1},{2}", BitConverter.ToUInt32(counts,0),
            BitConverter.ToUInt32(counts,4), BitConverter.ToUInt32(counts,8));
    }
    public static string ChronosSample(SafeProcessHandle game, IntPtr module, bool sparks, uint dataRva) {
        uint baseRva = unchecked((uint)module.ToInt64());
        byte[] timers = Snapshot(game);
        uint data = baseRva + dataRva;
        uint invalid = BitConverter.ToUInt32(Read(game,data+0x84,4),0);
        uint head = data+0xc7c;
        uint scene = BitConverter.ToUInt32(Read(game,head,4),0);
        byte[] stats = null, counts = null;
        if (scene >= 0x10000 && scene < 0xffff0000) {
            try {
                stats = Read(game,scene+0x18,32);
                if (sparks) counts = Read(game,scene+0x528,12);
                if (scene != BitConverter.ToUInt32(Read(game,head,4),0)) stats = null;
            } catch (Win32Exception) { stats = null; } // scene released during read
        }
        return Decode(timers,invalid,stats) + SparkCounts(stats == null ? null : counts);
    }
}
'@
}

function Get-PacingRow([byte[]]$Before, [byte[]]$After, [double]$Duration) {
    $frames = [long][BitConverter]::ToUInt32($After, 0) - [long][BitConverter]::ToUInt32($Before, 0)
    if ($frames -lt 3 -or $Duration -le 0) { return }
    $row = [ordered]@{
        Time = (Get-Date).ToString('yyyy-MM-dd HH:mm:ss.fff')
        Frames = $frames
        EngineHz = [math]::Round($frames / $Duration, 2)
    }
    foreach ($name in $timers.Keys) {
        $offset = $timers[$name] - $first
        $a = [double][BitConverter]::ToSingle($Before, $offset)
        $b = [double][BitConverter]::ToSingle($After, $offset)
        $delta = $b - $a
        if ([double]::IsNaN($delta) -or $delta -lt 0 -or $delta -gt $Duration + 0.25) { return }
        $row[$name] = [math]::Round(1000 * $delta / $frames, 3)
    }
    # Discard resets and partial/loading windows. Counters update at different
    # points in the loop, so endpoints may be out of phase by a single frame.
    if ($row.LoopMs -le 0 -or [math]::Abs($row.LoopMs - $row.ProcessMs - $row.SleepMs) -gt 3) { return }
    # The stats overlay can reset timers without resetting the frame number.
    if ($row.LoopMs * $frames -lt 700 * $Duration) { return }
    [pscustomobject]$row
}

if ($SelfTest) {
    $a = [byte[]]::new(0x178)
    $b = [byte[]]::new(0x178)
    [BitConverter]::GetBytes([int]32).CopyTo($b, 0)
    [BitConverter]::GetBytes([single]1).CopyTo($b, $timers.LoopMs - $first)
    [BitConverter]::GetBytes([single]0.544).CopyTo($b, $timers.ProcessMs - $first)
    [BitConverter]::GetBytes([single]0.456).CopyTo($b, $timers.SleepMs - $first)
    [BitConverter]::GetBytes([single]0.064).CopyTo($b, $timers.ShowMs - $first)
    $r = Get-PacingRow $a $b 1
    if ($r.EngineHz -ne 32 -or $r.LoopMs -ne 31.25 -or $r.ProcessMs -ne 17 -or
        $r.SleepMs -ne 14.25 -or $r.ShowMs -ne 2 -or (Get-PacingRow $b $a 1)) {
        throw 'Timer decoding failed'
    }
    $c = [byte[]]::new(0x178)
    [BitConverter]::GetBytes([int]64).CopyTo($c, 0)
    if (Get-PacingRow $b $c 1) { throw 'Accepted a counter reset' }
    [BitConverter]::GetBytes([single]0.01).CopyTo($c, $timers.LoopMs - $first)
    [BitConverter]::GetBytes([single]0.01).CopyTo($c, $timers.ProcessMs - $first)
    if (Get-PacingRow $a $c 1) { throw 'Accepted partial timer data' }
    $stats = [byte[]]::new(32)
    $stats[28]=7; $stats[0]=6; $stats[4]=5; $stats[8]=1; $stats[20]=2
    if ([CryostasisTimers]::SparkCounts($stats) -ne ',6,5,1' -or
        [CryostasisTimers]::SparkCounts($null) -ne ',,,') { throw 'Spark counter decoding failed' }
    [BitConverter]::GetBytes([single]5.25).CopyTo($b, $timers.FetchMs - $first)
    [BitConverter]::GetBytes([single]0.5).CopyTo($b, $timers.SleepMs - $first)
    [BitConverter]::GetBytes([single]0.125).CopyTo($b, $timers.EmittersMs - $first)
    [BitConverter]::GetBytes([single]0.75).CopyTo($b, $timers.ProcessMs - $first)
    [BitConverter]::GetBytes([single]0.25).CopyTo($b, $timers.RenderMs - $first)
    if ([CryostasisTimers]::Decode($b,4000,$stats) -ne '32,5.25,0.5,0.125,0.75,0.25,4000,7,6,5,1,2' -or
        [CryostasisTimers]::Decode($b,4000,$null) -ne '32,5.25,0.5,0.125,0.75,0.25,4000,,,,,') {
        throw 'Chronos counter layout failed'
    }
    $reader = [CryostasisTimers+Costs]::new()
    $ring = [byte[]]::new(5128)
    $ring[0]=17; $ring[4]=1; $ring[8]=1; $ring[12]=7; $ring[76]=3
    if ($reader.DecodeBuffer($ring,50)) { throw 'Accepted incomplete cost sample' }
    $ring[84]=1
    if ($reader.DecodeBuffer($ring,60).Trim() -ne '60,17,1,7,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,3,0' -or
        $reader.DecodeBuffer($ring,70)) { throw 'Cost offsets or duplicate detection failed' }
    $ring[4]=66
    for ($i=3; $i -le 66; ++$i) {
        $off=8+(($i-1)%64)*80
        $ring[$off]=$i; $ring[$off+76]=$i
    }
    if (($reader.DecodeBuffer($ring,80).Trim() -split '\n').Count -ne 64 -or
        $reader.Lost -ne 1 -or $reader.Written -ne 65) { throw 'Cost ring wrap failed' }
    $ring[0]=18; $ring[4]=1; $ring[8]=1; $ring[84]=1
    if (!$reader.DecodeBuffer($ring,90)) { throw 'New scene not detected' }
    Write-Host 'Verified executable, timer arithmetic, Chronos decoding, cost ring and reset handling. Game not started.'
    return
}

Write-Host 'Waiting for Cryostasis. Leave d.showstats off. Ctrl+C stops recording.'
$waitClock = [Diagnostics.Stopwatch]::StartNew()
do {
    $target = Get-Process -Name Cryostasis -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -eq $game } | Select-Object -First 1
    if (!$target -and $WaitSeconds -and $waitClock.Elapsed.TotalSeconds -ge $WaitSeconds) {
        Write-Host 'No game launch detected before timeout.'
        return
    }
    if (!$target) { Start-Sleep -Seconds 1 }
} until ($target)
if ($target.MainModule.BaseAddress.ToInt64() -ne 0x400000 -or
    (Get-FileHash -LiteralPath $target.Path -Algorithm SHA256).Hash -ne $expected) {
    throw 'Unexpected game build or base address.'
}
$file = Join-Path $PSScriptRoot ("Pacing-{0:yyyyMMdd-HHmmss}-{1}.log" -f (Get-Date),$PID)
$opts = @{}
if ($PSVersionTable.PSVersion.Major -lt 6) { $opts.NoTypeInformation = $true }
$handle = [CryostasisTimers]::Open($target.Id)
try {
    if ($Chronos) {
        $deadline = [Diagnostics.Stopwatch]::StartNew()
        do {
            $target.Refresh()
            $mod = $target.Modules | Where-Object { $_.FileName -eq $proxy } | Select-Object -First 1
            if (!$mod) { Start-Sleep -Milliseconds 250 }
        } until ($mod -or $target.HasExited -or $deadline.Elapsed.TotalSeconds -ge 90)
        if (!$mod -or (Get-FileHash -LiteralPath $mod.FileName -Algorithm SHA256).Hash -ne $proxyHash) {
            throw 'Verified PhysX Fix module unavailable or changed.'
        }
        # Keep raw cumulative readings, including zero-frame and recovery samples.
        # The ordinary interval filter would discard a multi-second hang.
        $file = Join-Path $PSScriptRoot ("Chronos-{0:yyyyMMdd-HHmmss}-{1}.log" -f (Get-Date),$PID)
        $writer = [IO.StreamWriter]::new($file,$false,[Text.Encoding]::ASCII)
        $costWriter = $null
        try {
            if ($costTrace) {
                $reader = [CryostasisTimers+Costs]::new()
                $costFile = [IO.Path]::ChangeExtension($file,'cost.log')
                $costWriter = [IO.StreamWriter]::new($costFile,$false,[Text.Encoding]::ASCII)
                $costWriter.WriteLine('PollMs,SceneKey,Sequence,Call,Frame,IntervalUs,SceneSteps,CpuSteps,SimulateUs,GapUs,FetchUs,Polls,FetchKCycles,PositiveParticles,NegativeParticles,ActiveBursts,Bursts,Fluids,GpuParticles,ObserveUs,Flags')
                Write-Host "Recording spark timings to $costFile"
            }
            $writer.WriteLine('Time,ElapsedMs,Frames,FetchSeconds,SleepSeconds,EmittersSeconds,ProcessSeconds,RenderSeconds,InvalidViscosity,Created,PeakLive,PeakGPU,Fallbacks,Failed,PositiveCPU,NegativeCPU,SparkRetries')
            Write-Host "Recording to $file"
            $clock = [Diagnostics.Stopwatch]::StartNew()
            $count = 0
            $lastRenderer = ''
            while (!$target.HasExited -and $clock.Elapsed.TotalSeconds -lt $Seconds) {
                try { $sample = [CryostasisTimers]::ChronosSample($handle,$mod.BaseAddress,$sparkCounters,$dataRva) }
                catch { if ($target.WaitForExit(1000)) { break }; throw }
                $writer.WriteLine(('{0:yyyy-MM-dd HH:mm:ss.fff},{1},{2}' -f [DateTime]::Now,$clock.ElapsedMilliseconds,$sample))
                if ($costWriter) {
                    $costWriter.Write($reader.Poll($handle,$mod.BaseAddress,$dataRva,$clock.ElapsedMilliseconds))
                }
                if ((++$count % 20) -eq 0) {
                    try {
                        $renderer = [CryostasisTimers]::Renderer($handle)
                        if ($renderer -ne $lastRenderer) {
                            Write-Host "Renderer at $($clock.ElapsedMilliseconds) ms: $renderer"
                            $lastRenderer = $renderer
                        }
                    } catch [System.ComponentModel.Win32Exception] { } # closing scene or game
                    $writer.Flush()
                    if ($costWriter) { $costWriter.Flush() }
                }
                Start-Sleep -Milliseconds 50
            }
            Write-Host "Recorded $count Chronos samples."
        } finally {
            $writer.Dispose()
            if ($costWriter) {
                $costWriter.Dispose()
                Write-Host "Recorded $($reader.Written) physics updates, $($reader.Lost) overwritten before reading."
            }
        }
        return
    }
    $clock = [Diagnostics.Stopwatch]::StartNew()
    $before = [CryostasisTimers]::Snapshot($handle)
    $last = $clock.Elapsed.TotalSeconds
    $count = 0
    while (!$target.HasExited -and $last -lt $Seconds) {
        Start-Sleep -Milliseconds 1000
        if ($target.HasExited) { break }
        try { $after = [CryostasisTimers]::Snapshot($handle) }
        catch { if ($target.WaitForExit(1000)) { break }; throw }
        $now = $clock.Elapsed.TotalSeconds
        $row = Get-PacingRow $before $after ($now - $last)
        if ($row) {
            $row | Export-Csv @opts -LiteralPath $file -Append
            if (++$count -eq 1) { Write-Host "Recording to $file" }
        }
        $before = $after
        $last = $now
    }
    Write-Host "Recorded $count valid windows."
} finally {
    $handle.Dispose()
}
