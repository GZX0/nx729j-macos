# Sample a single Windows hotspot client. No admin rights or phone login needed.
# Rates are for the hotspot interface, so keep just one client connected.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Phone,
    [ValidateRange(4,120)][int]$Count = 30,
    [ValidateRange(250,2000)][int]$IntervalMs = 1000,
    [ValidateRange(1000,20000)][int]$TimeoutMs = 10000,
    [ValidateRange(1,65535)][int]$BeaconTu
)

function Measure-Nx729jPhase {
    param([object[]]$Samples, [double]$PeriodMs)
    # Mean resultant length. Use identical pairs for send and estimated
    # reply phase. Timeouts must never become zero-millisecond replies.
    $sx = $sy = $rx = $ry = 0.0
    $count = 0
    foreach ($point in $Samples) {
        if ($point.State -ne 'Success' -or $null -eq $point.RttMs) { continue }
        $angle = 2 * [Math]::PI / $PeriodMs
        $sent = $angle * $point.StartMs
        $returned = $angle * ($point.StartMs + $point.RttMs)
        $sx += [Math]::Cos($sent)
        $sy += [Math]::Sin($sent)
        $rx += [Math]::Cos($returned)
        $ry += [Math]::Sin($returned)
        $count++
    }
    if ($count -lt 4) { return $null }
    [pscustomobject]@{
        PeriodMs=$PeriodMs
        Pairs=$count
        SendConcentration=[Math]::Round([Math]::Sqrt($sx*$sx + $sy*$sy) / $count, 3)
        ReplyConcentration=[Math]::Round([Math]::Sqrt($rx*$rx + $ry*$ry) / $count, 3)
    }
}

$ErrorActionPreference = 'Stop'
if ($Phone -notmatch '^192\.168\.137\.([1-9][0-9]{0,2})\z' -or
    [int]$Matches[1] -lt 2 -or [int]$Matches[1] -gt 254) {
    throw 'Provide one client IPv4 address on the Windows 192.168.137.0/24 hotspot.'
}
$route = @(Find-NetRoute -RemoteIPAddress $Phone)
$local = @($route | Where-Object { $_.IPAddress -eq '192.168.137.1' })
$nic = @([Net.NetworkInformation.NetworkInterface]::GetAllNetworkInterfaces() |
    Where-Object { $_.OperationalStatus -eq 'Up' -and
        $_.GetIPProperties().UnicastAddresses.Address.IPAddressToString -contains '192.168.137.1' })
if ($local.Count -ne 1 -or $nic.Count -ne 1 -or
    $nic[0].GetIPProperties().GetIPv4Properties().Index -ne $local[0].InterfaceIndex -or
    $route.NextHop -notcontains '0.0.0.0') {
    throw 'The active route does not use the local hotspot.'
}
$nic = $nic[0]
$previous = $nic.GetIPv4Statistics()
$clock = [Diagnostics.Stopwatch]::StartNew()
$pending = [Collections.Generic.List[object]]::new()
try {
    for ($i = 1; $i -le $Count; $i++) {
        $probe = [Net.NetworkInformation.Ping]::new()
        $sample = [pscustomobject]@{ Probe=$probe; Task=$null; Down=$null; Up=$null; StartMs=$null }
        $pending.Add($sample)
        # Start-Sleep can overshoot. A relative timestamp lets us compare
        # send and estimated reply spacing without assuming a fixed cadence.
        $start = $clock.Elapsed.TotalMilliseconds
        $sample.Task = $probe.SendPingAsync([ipaddress]$Phone, $TimeoutMs)
        $sample.StartMs = [Math]::Round($start, 3)
        Start-Sleep -Milliseconds $IntervalMs
        $current = $nic.GetIPv4Statistics()
        $elapsed = $clock.Elapsed.TotalMilliseconds - $start
        if ($current.BytesSent -lt $previous.BytesSent -or $current.BytesReceived -lt $previous.BytesReceived) {
            throw 'Interface counters reset. Restart the sample after reconnection.'
        }
        $sample.Down = [Math]::Round(($current.BytesSent - $previous.BytesSent) * 0.008 / $elapsed, 2)
        $sample.Up = [Math]::Round(($current.BytesReceived - $previous.BytesReceived) * 0.008 / $elapsed, 2)
        $previous = $current
    }
    # Read the OS-measured RTT, never elapsed time while waiting for other replies.
    $rows = foreach ($sample in $pending) {
        $reply = $sample.Task.GetAwaiter().GetResult()
        $ms = if ($reply.Status -eq 'Success') { $reply.RoundtripTime } else { $null }
        [pscustomobject]@{ State=$reply.Status.ToString(); RttMs=$ms; DownMbps=$sample.Down; UpMbps=$sample.Up; StartMs=$sample.StartMs }
    }
    $ok = @($rows | Where-Object State -eq 'Success' | Sort-Object RttMs)
    $n = $ok.Count
    $result = [ordered]@{ Sent=$Count; Replies=$n; TimeoutMs=$TimeoutMs; MedianMs=$null; P95Ms=$null; MaxMs=$null }
    if ($n) {
        $result.MedianMs = ($ok[($n-1) -shr 1].RttMs + $ok[$n -shr 1].RttMs) / 2
        $result.P95Ms = $ok[[Math]::Ceiling(0.95 * $n) - 1].RttMs
        $result.MaxMs = $ok[-1].RttMs
    }
    if ($PSBoundParameters.ContainsKey('BeaconTu')) {
        $result.BeaconTiming = Measure-Nx729jPhase $rows ($BeaconTu * 1.024)
        $result.Reference100ms = Measure-Nx729jPhase $rows 100.0
    }
    $result.Samples = $rows
    $result | ConvertTo-Json -Depth 3
} finally {
    foreach ($sample in $pending) { $sample.Probe.Dispose() }
}
