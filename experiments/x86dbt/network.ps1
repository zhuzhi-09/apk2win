# How Android is in the network. It counts from the next start on; without arguments: how it is now.
#   network.ps1 shared               it has Windows' address, and every port only once for both
#   network.ps1 nat                  an address of its own inside this machine (10.0.2.15); Windows is 10.0.2.2 there, and reaches Android at 127.77.0.2
#   network.ps1 bridge [address]     an address of its own in the local network; Windows asks for an administrator once
#   network.ps1 remove               takes that address away again, and goes back to "shared"
param([ValidateSet('', 'shared', 'nat', 'bridge', 'remove')][string]$Mode = '', [string]$Address = '', [int]$Card = 0, [switch]$Elevated)
$ErrorActionPreference = 'Stop'
$file = Join-Path $PSScriptRoot 'out\network'
$now = if (Test-Path $file) { (Get-Content $file -TotalCount 1).Trim() } else { 'shared' }
function Set-Mode([string]$how) { [IO.File]::WriteAllText($file, "$how`n"); Write-Host "From the next start of Android on: $how" }

if ($Elevated) { # the part that needs an administrator
    try {
        if ($Mode -eq 'bridge') {
            # Else Windows would give up DHCP for an address that is set by hand.
            if ((Get-NetIPInterface -InterfaceIndex $Card -AddressFamily IPv4).Dhcp -eq 'Enabled') { netsh interface ipv4 set interface $Card dhcpstaticipcoexistence=enabled | Out-Null }
            $prefix = (Get-NetIPAddress -InterfaceIndex $Card -AddressFamily IPv4 | Where-Object { $_.PrefixOrigin -ne 'WellKnown' } | Select-Object -First 1).PrefixLength
            New-NetIPAddress -InterfaceIndex $Card -IPAddress $Address -PrefixLength $prefix -SkipAsSource $true | Out-Null # Windows itself does not use it for its connections
        } else { Remove-NetIPAddress -IPAddress $Address -Confirm:$false }
        exit 0
    } catch { Write-Host $_; Read-Host 'Enter closes this window'; exit 1 }
}
function Invoke-Admin([string]$what, [int]$card) {
    $p = Start-Process powershell -Verb RunAs -Wait -PassThru -ArgumentList "-NoProfile -ExecutionPolicy Bypass -File `"$PSCommandPath`" $what $Address -Card $card -Elevated"
    if ($p.ExitCode) { throw 'It was not changed.' }
}
switch ($Mode) {
    '' { "Now: $now"; return }
    'shared' { Set-Mode 'shared' }
    'nat' { Set-Mode 'nat' }
    'remove' {
        if ($now -notlike 'bridge *') { 'There is no such address.'; return }
        $Address = $now.Substring(7)
        if (Get-NetIPAddress -IPAddress $Address -ErrorAction SilentlyContinue) { Invoke-Admin 'remove' 0 }
        Set-Mode 'shared'
    }
    'bridge' {
        # The card that has a way out; tunnels of proxies and VPNs are not one.
        $c = Get-NetAdapter -Physical | Where-Object Status -eq 'Up' | ForEach-Object { Get-NetIPConfiguration -InterfaceIndex $_.ifIndex } | Where-Object IPv4DefaultGateway | Select-Object -First 1
        if (!$c) { throw 'No network card with a gateway.' }
        $own = $c.IPv4Address | Where-Object { $_.IPAddress -notlike '169.254.*' } | Select-Object -First 1
        if (!$Address) {
            if ($own.PrefixLength -ne 24) { throw "Say which address: network.ps1 bridge <address>. That of Windows is $($own.IPAddress)/$($own.PrefixLength)." }
            $net = $own.IPAddress.Substring(0, $own.IPAddress.LastIndexOf('.') + 1)
            foreach ($i in 240..200) { # high ones are seldom given out by routers
                $a = "$net$i"
                if ((Get-NetIPAddress -IPAddress $a -ErrorAction SilentlyContinue) -or (Test-Connection $a -Count 1 -Quiet)) { continue }
                if ((Get-NetNeighbor -IPAddress $a -ErrorAction SilentlyContinue).State -in 'Reachable', 'Stale', 'Delay', 'Probe', 'Permanent') { continue } # it answers no ping, but is there
                $Address = $a
                break
            }
            if (!$Address) { throw 'No free address found.' }
        }
        if (!(Get-NetIPAddress -IPAddress $Address -ErrorAction SilentlyContinue)) {
            Write-Host "$($c.InterfaceAlias) ($($own.IPAddress)) gets a second address for Android: $Address"
            Invoke-Admin 'bridge' $c.InterfaceIndex
        }
        for ($i = 0; $i -lt 20 -and (Get-NetIPAddress -IPAddress $Address -ErrorAction SilentlyContinue).AddressState -ne 'Preferred'; $i++) { Start-Sleep -Milliseconds 300 }
        $s = (Get-NetIPAddress -IPAddress $Address -ErrorAction SilentlyContinue).AddressState
        if ($s -ne 'Preferred') { throw "Windows says about ${Address}: $s. Does another machine have it?" }
        Set-Mode "bridge $Address"
        'If the router gives out addresses up to there, keep this one out of its range.'
    }
}
