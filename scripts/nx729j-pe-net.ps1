param(
    [string]$InterfaceAlias
)

$ErrorActionPreference = 'Stop'
$pattern = 'RNDIS|Remote NDIS|NX729J Linux PE|USB Ethernet'
if ([string]::IsNullOrWhiteSpace($InterfaceAlias)) {
    $matches = @(Get-NetAdapter | Where-Object {
        $_.Status -ne 'Disabled' -and
        ($_.Name -match $pattern -or $_.InterfaceDescription -match $pattern)
    })
    if ($matches.Count -ne 1) {
        $matches | Format-Table -AutoSize Name, Status, InterfaceDescription
        throw 'Pass -InterfaceAlias with the single RNDIS adapter name.'
    }
    $InterfaceAlias = $matches[0].Name
}

$adapter = Get-NetAdapter -Name $InterfaceAlias
Set-NetIPInterface -InterfaceIndex $adapter.ifIndex -Dhcp Disabled -AddressFamily IPv4
if (-not (Get-NetIPAddress -InterfaceIndex $adapter.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
        Where-Object IPAddress -eq '172.16.42.2')) {
    New-NetIPAddress -InterfaceIndex $adapter.ifIndex -IPAddress 172.16.42.2 -PrefixLength 24
}
Test-NetConnection 172.16.42.1 -Port 2222
