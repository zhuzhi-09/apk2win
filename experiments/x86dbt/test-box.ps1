# The network modes, see linux_box.inc and test-box.py. Run by regress.ps1; Mode "bridge" needs an address that Windows has besides its first one.
param([string]$Ubuntu, [string]$Mode = 'nat', [string]$Address = '10.0.2.15', [string]$At = '127.77.0.2', [string]$Windows = '10.0.2.2', [int]$Port = 45998)
$dbt = Join-Path $PSScriptRoot 'out\dbt.exe'
Copy-Item (Join-Path $PSScriptRoot 'test-box.py') (Join-Path $Ubuntu 'tmp\test-box.py') -Force
$out = Join-Path $env:TEMP 'x86dbt-box.txt'
$l = New-Object Net.Sockets.TcpListener([Net.IPAddress]::Any, $Port); $l.ExclusiveAddressUse = $false; $l.Start()
$env:X86DBT_NET = if ($Mode -eq 'nat') { 'nat' } else { "bridge $Address" }
try {
    $p = Start-Process $dbt -ArgumentList '--rootfs', $Ubuntu, '/usr/bin/python3', '/tmp/test-box.py', $Mode, $Address, $Port, $Windows -NoNewWindow -PassThru -RedirectStandardOutput $out -RedirectStandardError "$out.err"
    $said = $false
    for ($i = 0; $i -lt 400 -and !$p.HasExited; $i++) {
        if ($l.Pending()) { $c = $l.AcceptTcpClient(); $b = [Text.Encoding]::ASCII.GetBytes('windows'); $c.GetStream().Write($b, 0, $b.Length) }
        if (!$said -and (Select-String -Quiet 'READY' $out)) {
            $said = $true
            $c = New-Object Net.Sockets.TcpClient($At, $Port); $b = [Text.Encoding]::ASCII.GetBytes('hello'); $c.GetStream().Write($b, 0, $b.Length)
            $c.ReceiveTimeout = 5000; $r = New-Object byte[] 9; $n = $c.GetStream().Read($r, 0, 9); "Windows got: $([Text.Encoding]::ASCII.GetString($r, 0, $n))"
        }
        Start-Sleep -Milliseconds 100
    }
    if (!$p.HasExited) { Stop-Process -Id $p.Id -Force; 'no end after 40 s' }
} finally { $l.Stop(); $env:X86DBT_NET = $null; Remove-Item (Join-Path $Ubuntu 'tmp\test-box.py') -ErrorAction SilentlyContinue }
Get-Content $out, "$out.err"
