# watch_usb.ps1 - USB device change monitor (read-only, changes nothing)
#
# Purpose: MTK BROM download mode may only stay alive for a few seconds.
#          This script polls the device list and prints every arrival/removal
#          with a timestamp, so you can see exactly what appears when you
#          plug in / reset the watch.
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\watch_usb.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\tools\watch_usb.ps1 -Seconds 60
#
# MediaTek VID is 0x0E8D -> lines tagged [MTK] are the interesting ones.

param(
    [int]$Seconds = 180,
    [int]$IntervalMs = 250
)

$ErrorActionPreference = 'SilentlyContinue'

function Get-DeviceMap {
    $map = @{}
    $devs = Get-PnpDevice -PresentOnly
    foreach ($d in $devs) {
        if ($null -eq $d.InstanceId) { continue }
        # skip noisy root hubs / generic controllers
        if ($d.FriendlyName -match 'Root Hub|ROOT_HUB|Host Controller|XHCI|eXtensible') { continue }
        $map[$d.InstanceId] = $d.FriendlyName
    }
    return $map
}

$deadline = (Get-Date).AddSeconds($Seconds)
$prev = Get-DeviceMap

Write-Host ""
Write-Host "=== USB watch started ===============================" -ForegroundColor Cyan
Write-Host ("baseline devices: {0}   duration: {1}s" -f $prev.Count, $Seconds)
Write-Host "Now plug in / reset the watch. Watching..." -ForegroundColor Cyan
Write-Host "====================================================" -ForegroundColor Cyan
Write-Host ""

while ((Get-Date) -lt $deadline) {
    Start-Sleep -Milliseconds $IntervalMs
    $cur = Get-DeviceMap
    $ts = (Get-Date).ToString('HH:mm:ss.fff')

    foreach ($k in $cur.Keys) {
        if (-not $prev.ContainsKey($k)) {
            $name = $cur[$k]
            if ($k -match 'VID_0E8D') {
                Write-Host ("[{0}] + [MTK] {1}" -f $ts, $name) -ForegroundColor Green
                Write-Host ("            {0}" -f $k) -ForegroundColor Green
            } else {
                Write-Host ("[{0}] + {1}" -f $ts, $name)
                Write-Host ("            {0}" -f $k)
            }
        }
    }

    foreach ($k in $prev.Keys) {
        if (-not $cur.ContainsKey($k)) {
            $name = $prev[$k]
            if ($k -match 'VID_0E8D') {
                Write-Host ("[{0}] - [MTK] {1}" -f $ts, $name) -ForegroundColor Magenta
            } else {
                Write-Host ("[{0}] - {1}" -f $ts, $name) -ForegroundColor DarkGray
            }
        }
    }

    $prev = $cur
}

Write-Host ""
Write-Host "=== USB watch finished ===" -ForegroundColor Cyan
