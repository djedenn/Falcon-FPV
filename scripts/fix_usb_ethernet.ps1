param(
    [string]$InterfaceAlias = "",
    [string]$LocalIp = "192.168.1.2",
    [int]$PrefixLength = 24,
    [string]$VtxHost = "192.168.1.10"
)

$ErrorActionPreference = "Stop"

function Test-UsbVtxNic {
    param($Adapter)
    $desc = "$($Adapter.InterfaceDescription) $($Adapter.Name)"
    if ($desc -match "Corechip|SR9900|RNDIS|USB.*Ethernet") { return $true }
    $ips = Get-NetIPAddress -InterfaceIndex $Adapter.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue
    if ($ips | Where-Object { $_.IPAddress -like "169.254.*" }) { return $true }
    return $false
}

$targets = @()
if ($InterfaceAlias) {
    $a = Get-NetAdapter -Name $InterfaceAlias -ErrorAction Stop
    $targets = @($a)
} else {
    $upNics = Get-NetAdapter | Where-Object { $_.Status -eq "Up" }
    foreach ($nic in $upNics) {
        if (-not (Test-UsbVtxNic $nic)) { continue }
        $ips = Get-NetIPAddress -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue
        $hasValid192 = $ips | Where-Object { $_.IPAddress -like "192.168.1.*" -and $_.IPAddress -ne $VtxHost }
        $hasApipa = $ips | Where-Object { $_.IPAddress -like "169.254.*" }
        if (-not $hasValid192 -or $hasApipa -or -not $ips) {
            $targets += $nic
        }
    }
}

if ($targets.Count -eq 0) {
    Write-Host "[usb-eth] No APIPA/unconfigured USB-C Ethernet NIC found."
} else {
    foreach ($nic in $targets) {
        Write-Host "[usb-eth] Configuring '$($nic.Name)' ($($nic.InterfaceDescription)) -> ${LocalIp}/${PrefixLength} (no gateway/DNS)..."
        Get-NetIPAddress -InterfaceIndex $nic.ifIndex -AddressFamily IPv4 -ErrorAction SilentlyContinue |
            Remove-NetIPAddress -Confirm:$false -ErrorAction SilentlyContinue
        Set-NetIPInterface -InterfaceIndex $nic.ifIndex -Dhcp Disabled -ErrorAction SilentlyContinue | Out-Null
        New-NetIPAddress -InterfaceIndex $nic.ifIndex -IPAddress $LocalIp -PrefixLength $PrefixLength -ErrorAction Stop | Out-Null
    }
}

Write-Host "[usb-eth] Probing http://${VtxHost}:8080/api/status ..."
try {
    $st = Invoke-RestMethod -Uri "http://${VtxHost}:8080/api/status" -TimeoutSec 3
    if ($st.ok) {
        Write-Host "[usb-eth] OK: Air Unit connected (rf_state=$($st.data.rf_state), preset=$($st.data.preset), ch=$($st.data.channel), bw=$($st.data.bw_mhz)MHz)"
        exit 0
    }
} catch {
    Write-Host "[usb-eth] VTX HTTP :8080 not yet reachable: $($_.Exception.Message)"
    exit 1
}
