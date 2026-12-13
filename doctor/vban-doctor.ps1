<#
  vban-doctor.ps1 - read-only audio/VBAN diagnostics for a Windows PC running Voicemeeter.

  It changes NOTHING. It reads:
    - Voicemeeter's live settings (VBAN streams, strip/bus routing, labels) and levels via VoicemeeterRemote
    - Windows Firewall rules and network profile
    - Which process owns the VBAN UDP ports
    - (if run as Administrator) a 5-second packet count from the Mac with pktmon
  Then it prints findings and sends the full report back to the Mac (UDP port 6990).

  Usage (PowerShell):  .\vban-doctor.ps1 -MacIP <Mac IP> -Port 6980
#>
param(
    [string]$MacIP = "__MAC_IP__",
    [int]$Port = __PORT__,
    [int]$ReportPort = 6990
)

$ErrorActionPreference = "Continue"
$report = New-Object System.Collections.Generic.List[string]
$findings = New-Object System.Collections.Generic.List[string]
function Out-Line([string]$s) { $report.Add($s); Write-Host $s }
function Find([string]$s) { $findings.Add($s) }

$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
Out-Line "=== VBAN DOCTOR (Windows) $(Get-Date -Format s) ==="
Out-Line "Computer: $env:COMPUTERNAME   Admin: $isAdmin   Mac: ${MacIP}:$Port"

# ---------------------------------------------------------------- Network
Out-Line ""
Out-Line "--- Network ---"
$myIPs = @(Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue | Where-Object { $_.IPAddress -notlike "127.*" -and $_.IPAddress -notlike "169.254.*" })
foreach ($ip in $myIPs) { Out-Line ("IP {0}/{1} on {2}" -f $ip.IPAddress, $ip.PrefixLength, $ip.InterfaceAlias) }
foreach ($p in Get-NetConnectionProfile -ErrorAction SilentlyContinue) {
    Out-Line ("Profile: {0} = {1}" -f $p.InterfaceAlias, $p.NetworkCategory)
    if ("$($p.NetworkCategory)" -eq "Public") { Find "Network '$($p.InterfaceAlias)' is PUBLIC: Windows blocks most incoming traffic there. Set it to Private (Settings > Network > Properties) or add an explicit firewall rule." }
}
$ping = Test-Connection -ComputerName $MacIP -Count 2 -Quiet -ErrorAction SilentlyContinue
Out-Line "Ping Mac ${MacIP}: $ping"
if (-not $ping) { Find "Cannot ping the Mac at $MacIP (could just be ICMP blocked; check the IP)." }

# ---------------------------------------------------------------- Firewall
Out-Line ""
Out-Line "--- Firewall ---"
foreach ($fp in Get-NetFirewallProfile -ErrorAction SilentlyContinue) { Out-Line ("Profile {0}: Enabled={1} DefaultInbound={2}" -f $fp.Name, $fp.Enabled, $fp.DefaultInboundAction) }
$portRules = @()
try {
    $portRules = Get-NetFirewallPortFilter -Protocol UDP -ErrorAction SilentlyContinue |
        Where-Object { "$($_.LocalPort)" -match "(^|\D)$Port(\D|$)" } |
        Get-NetFirewallRule -ErrorAction SilentlyContinue | Where-Object { $_.Direction -eq "Inbound" }
} catch {}
$appRules = @()
try {
    $appRules = Get-NetFirewallApplicationFilter -ErrorAction SilentlyContinue | Where-Object { $_.Program -match "voicemeeter" } |
        Get-NetFirewallRule -ErrorAction SilentlyContinue | Where-Object { $_.Direction -eq "Inbound" }
} catch {}
foreach ($r in @($portRules) + @($appRules)) {
    if ($r) { Out-Line ("Rule: '{0}' Enabled={1} Action={2} Profile={3}" -f $r.DisplayName, $r.Enabled, $r.Action, $r.Profile) }
}
$allow = @(@($portRules) + @($appRules) | Where-Object { $_ -and "$($_.Enabled)" -eq "True" -and "$($_.Action)" -eq "Allow" })
$block = @(@($portRules) + @($appRules) | Where-Object { $_ -and "$($_.Enabled)" -eq "True" -and "$($_.Action)" -eq "Block" })
if ($block.Count -gt 0) { Find "A firewall rule BLOCKS Voicemeeter or UDP $Port inbound: $($block[0].DisplayName). Block rules win over allow rules." }
if ($allow.Count -eq 0) { Find "No inbound firewall rule allows UDP $Port or Voicemeeter. Run as admin: New-NetFirewallRule -DisplayName 'VBAN from Mac' -Direction Inbound -Protocol UDP -LocalPort $Port -RemoteAddress $MacIP -Action Allow" }

# ---------------------------------------------------------------- UDP ports
Out-Line ""
Out-Line "--- UDP ports ---"
$eps = @(Get-NetUDPEndpoint -ErrorAction SilentlyContinue | Where-Object { $_.LocalPort -in @(6980, 6981, 6982, $Port) })
foreach ($e in $eps) {
    $pn = (Get-Process -Id $e.OwningProcess -ErrorAction SilentlyContinue).ProcessName
    Out-Line ("UDP {0}:{1} owned by {2} (pid {3})" -f $e.LocalAddress, $e.LocalPort, $pn, $e.OwningProcess)
}
if (-not ($eps | Where-Object { $_.LocalPort -eq $Port })) { Find "Nothing is listening on UDP $Port on this PC. Voicemeeter listens on the port set in its VBAN window (incoming streams)." }

# ---------------------------------------------------------------- Voicemeeter
Out-Line ""
Out-Line "--- Voicemeeter ---"
$vmProc = Get-Process | Where-Object { $_.ProcessName -match "^voicemeeter" }
foreach ($p in $vmProc) { Out-Line "Process: $($p.ProcessName) (pid $($p.Id))" }
if (-not $vmProc) { Find "Voicemeeter is not running." }

$dllDir = $null
foreach ($k in "HKLM:\SOFTWARE\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\VB:Voicemeeter {17359A74-1236-5467}",
               "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Uninstall\VB:Voicemeeter {17359A74-1236-5467}") {
    $u = (Get-ItemProperty $k -ErrorAction SilentlyContinue).UninstallString
    if ($u) { $dllDir = Split-Path ($u.Trim('"')) -Parent; break }
}
if (-not $dllDir) { $dllDir = "C:\Program Files (x86)\VB\Voicemeeter" }
$dll = Join-Path $dllDir "VoicemeeterRemote64.dll"

$vmType = 0
if ($vmProc -and (Test-Path $dll)) {
    $src = @"
using System; using System.Text; using System.Runtime.InteropServices;
public static class VMR {
  [DllImport(@"$dll")] public static extern int VBVMR_Login();
  [DllImport(@"$dll")] public static extern int VBVMR_Logout();
  [DllImport(@"$dll")] public static extern int VBVMR_GetVoicemeeterType(ref int t);
  [DllImport(@"$dll")] public static extern int VBVMR_IsParametersDirty();
  [DllImport(@"$dll")] public static extern int VBVMR_GetParameterFloat(string p, ref float v);
  [DllImport(@"$dll")] public static extern int VBVMR_GetParameterStringA(string p, StringBuilder s);
  [DllImport(@"$dll")] public static extern int VBVMR_GetLevel(int type, int ch, ref float v);
}
"@
    try { Add-Type -TypeDefinition $src -ErrorAction Stop } catch { if ($_.Exception.Message -notmatch "already exists") { Out-Line "Could not load VoicemeeterRemote: $($_.Exception.Message)" } }
    try {
        $login = [VMR]::VBVMR_Login()
        Start-Sleep -Milliseconds 300
        [void][VMR]::VBVMR_IsParametersDirty()
        [void][VMR]::VBVMR_GetVoicemeeterType([ref]$vmType)
        $typeName = @{1 = "Voicemeeter"; 2 = "Banana"; 3 = "Potato" }[$vmType]
        Out-Line "Remote API login=$login  type=$typeName"

        function F([string]$n) { $v = [float]0; $rc = [VMR]::VBVMR_GetParameterFloat($n, [ref]$v); if ($rc -eq 0) { return $v } else { return $null } }
        function S([string]$n) { $sb = New-Object System.Text.StringBuilder 512; $rc = [VMR]::VBVMR_GetParameterStringA($n, $sb); if ($rc -eq 0) { return $sb.ToString() } else { return $null } }

        $nStrips = @{1 = 3; 2 = 5; 3 = 8 }[$vmType]; $nBus = @{1 = 2; 2 = 5; 3 = 8 }[$vmType]
        $busNames = @{1 = @("A", "B"); 2 = @("A1", "A2", "A3", "B1", "B2"); 3 = @("A1", "A2", "A3", "A4", "A5", "B1", "B2", "B3") }[$vmType]

        Out-Line ""
        Out-Line "Strips:"
        for ($i = 0; $i -lt $nStrips; $i++) {
            $routes = @(); foreach ($b in $busNames) { if ((F "Strip[$i].$b") -eq 1) { $routes += $b } }
            Out-Line ("  Strip[{0}] '{1}' gain={2} mute={3} -> {4}" -f $i, (S "Strip[$i].Label"), (F "Strip[$i].Gain"), (F "Strip[$i].Mute"), ($routes -join ","))
        }
        Out-Line "Buses:"
        for ($i = 0; $i -lt $nBus; $i++) {
            Out-Line ("  Bus[{0}] {1} '{2}' gain={3} mute={4} device='{5}'" -f $i, $busNames[$i], (S "Bus[$i].Label"), (F "Bus[$i].Gain"), (F "Bus[$i].Mute"), (S "Bus[$i].device.name"))
        }

        Out-Line ""
        $vbanOn = F "vban.Enable"
        $vbanReadable = ($null -ne $vbanOn) -or ($null -ne (S "vban.instream[0].name"))
        Out-Line "VBAN master switch: $vbanOn"
        if (-not $vbanReadable) { Out-Line "This Voicemeeter version does not expose VBAN settings to the Remote API; check the VBAN window by eye." }
        elseif ($vbanOn -ne 1) { Find "VBAN is switched OFF in Voicemeeter (VBAN button > top-left switch)." }

        $inFromMac = $false
        Out-Line "Incoming streams:"
        for ($i = 0; $i -lt 8; $i++) {
            $name = S "vban.instream[$i].name"; if ($null -eq $name) { break }
            $on = F "vban.instream[$i].on"; $ip = S "vban.instream[$i].ip"; $p = F "vban.instream[$i].port"
            Out-Line ("  in[{0}] on={1} name='{2}' from={3} port={4} route={5}" -f $i, $on, $name, $ip, $p, (F "vban.instream[$i].route"))
            if ($ip -eq $MacIP) {
                $inFromMac = $true
                if ($on -ne 1) { Find "Incoming stream $i from the Mac exists but is OFF." }
                if ($p -ne $Port) { Find "Incoming stream $i from the Mac listens on port $p, but the Mac sends to $Port." }
                if ($name -and $name -ne "Mac") { Find "Incoming stream $i expects name '$name' but the Mac sends 'Mac' (names must match exactly)." }
            }
        }
        if ($vbanReadable -and -not $inFromMac) { Find "No incoming VBAN stream is set to receive from the Mac ($MacIP). Add one: name 'Mac', IP $MacIP, port $Port, On." }

        $outToMac = $false
        Out-Line "Outgoing streams:"
        for ($i = 0; $i -lt 8; $i++) {
            $name = S "vban.outstream[$i].name"; if ($null -eq $name) { break }
            $on = F "vban.outstream[$i].on"; $ip = S "vban.outstream[$i].ip"; $p = F "vban.outstream[$i].port"
            Out-Line ("  out[{0}] on={1} name='{2}' to={3} port={4} sr={5} ch={6} bit={7} source={8}" -f $i, $on, $name, $ip, $p,
                (F "vban.outstream[$i].sr"), (F "vban.outstream[$i].channel"), (F "vban.outstream[$i].bit"), (F "vban.outstream[$i].route"))
            if ($ip -eq $MacIP) {
                $outToMac = $true
                if ($on -ne 1) { Find "Outgoing stream $i to the Mac is OFF." }
                if ($p -ne $Port) { Find "Outgoing stream $i goes to port $p, but the Mac listens on $Port." }
            }
        }
        if ($vbanReadable -and -not $outToMac) { Find "No outgoing VBAN stream points at the Mac ($MacIP)." }

        # Levels over 3 seconds: type 0 = strip input (pre-fader), type 3 = bus output.
        $stripCh = @{1 = @(2, 2, 8); 2 = @(2, 2, 2, 8, 8); 3 = @(2, 2, 2, 2, 2, 8, 8, 8) }[$vmType]
        $busCh = 8
        $inMax = @(0.0) * $stripCh.Count; $busMax = @(0.0) * $nBus
        for ($t = 0; $t -lt 30; $t++) {
            [void][VMR]::VBVMR_IsParametersDirty()
            $c = 0
            for ($s = 0; $s -lt $stripCh.Count; $s++) { for ($k = 0; $k -lt $stripCh[$s]; $k++) { $v = [float]0; [void][VMR]::VBVMR_GetLevel(0, $c, [ref]$v); if ($v -gt $inMax[$s]) { $inMax[$s] = $v }; $c++ } }
            for ($b = 0; $b -lt $nBus; $b++) { for ($k = 0; $k -lt $busCh; $k++) { $v = [float]0; [void][VMR]::VBVMR_GetLevel(3, $b * $busCh + $k, [ref]$v); if ($v -gt $busMax[$b]) { $busMax[$b] = $v } } }
            Start-Sleep -Milliseconds 100
        }
        function Db($x) { if ($x -le 0.00001) { "silent" } else { "{0:N1} dB" -f (20 * [math]::Log10($x)) } }
        Out-Line ""
        Out-Line "Peak levels over 3 s:"
        for ($s = 0; $s -lt $stripCh.Count; $s++) { Out-Line ("  Strip[{0}] input: {1}" -f $s, (Db $inMax[$s])) }
        for ($b = 0; $b -lt $nBus; $b++) { Out-Line ("  Bus {0} output: {1}" -f $busNames[$b], (Db $busMax[$b])) }

        [void][VMR]::VBVMR_Logout()
    } catch { Out-Line "Voicemeeter Remote API error: $($_.Exception.Message)" }
} elseif ($vmProc) {
    Out-Line "VoicemeeterRemote64.dll not found at $dll; skipping settings readout."
}

# ---------------------------------------------------------------- Packets from the Mac
Out-Line ""
Out-Line "--- Packets from the Mac (5 s) ---"
if ($isAdmin -and (Get-Command pktmon -ErrorAction SilentlyContinue)) {
    pktmon stop 2>$null | Out-Null
    pktmon filter remove 2>$null | Out-Null
    pktmon filter add VBANfromMac -i $MacIP -t UDP -p $Port | Out-Null
    $etl = Join-Path $env:TEMP "vban-doctor.etl"; $txt = Join-Path $env:TEMP "vban-doctor-pkts.txt"
    Remove-Item $etl, $txt -ErrorAction SilentlyContinue
    pktmon start --capture --pkt-size 64 --file-name $etl 2>$null | Out-Null
    Start-Sleep -Seconds 5
    pktmon stop 2>$null | Out-Null
    pktmon filter remove 2>$null | Out-Null
    pktmon format $etl -o $txt 2>$null | Out-Null
    if (-not (Test-Path $txt)) { pktmon etl2txt $etl -o $txt 2>$null | Out-Null }
    if (Test-Path $txt) {
        $hits = @(Select-String -Path $txt -SimpleMatch $MacIP).Count
        Out-Line "Packet log lines from ${MacIP} to UDP ${Port}: $hits  (VBAN at 48 kHz is ~190 packets/s, so a working stream gives hundreds)"
        if ($hits -eq 0) { Find "No packets from the Mac ($MacIP) reached this PC on UDP $Port in 5 s. Check Plantain's VBAN Send (IP of this PC, port $Port) and any switch/VLAN between the machines." }
    } else {
        Out-Line "pktmon ran but its log could not be converted to text."
    }
} else {
    Out-Line "Skipped: run PowerShell as Administrator to count packets with pktmon."
}

# ---------------------------------------------------------------- Findings + send back
Out-Line ""
Out-Line "=== FINDINGS ==="
if ($findings.Count -eq 0) { Out-Line "No problems found on this PC." } else { $n = 1; foreach ($f in $findings) { Out-Line ("{0}. {1}" -f $n, $f); $n++ } }

$text = ($report -join "`n")
$out = Join-Path $env:TEMP ("vban-doctor-{0}.txt" -f (Get-Date -Format yyyyMMdd-HHmmss))
$text | Set-Content -Path $out -Encoding UTF8
Write-Host "`nSaved: $out"

try {
    $udp = New-Object System.Net.Sockets.UdpClient
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($text)
    $chunk = 1200; $total = [math]::Ceiling($bytes.Length / $chunk); $id = Get-Random -Maximum 99999
    for ($i = 0; $i -lt $total; $i++) {
        $len = [math]::Min($chunk, $bytes.Length - $i * $chunk)
        $hdr = [System.Text.Encoding]::ASCII.GetBytes(("PLDIAG {0} {1} {2}`n" -f $id, $i, $total))
        $pkt = New-Object byte[] ($hdr.Length + $len)
        [Array]::Copy($hdr, 0, $pkt, 0, $hdr.Length)
        [Array]::Copy($bytes, $i * $chunk, $pkt, $hdr.Length, $len)
        for ($r = 0; $r -lt 3; $r++) { [void]$udp.Send($pkt, $pkt.Length, $MacIP, $ReportPort) }
        Start-Sleep -Milliseconds 5
    }
    $udp.Close()
    Write-Host "Report sent to the Mac ($MacIP UDP $ReportPort)."
} catch { Write-Host "Could not send report to the Mac: $($_.Exception.Message)" }
