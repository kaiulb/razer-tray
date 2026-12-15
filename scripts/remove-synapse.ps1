<#
.SYNOPSIS
  Silently uninstall Razer Synapse 4 and remove everything it leaves behind.  EXPERIMENTAL.
.DESCRIPTION
  WARNING: this removes ALL Razer software, services and drivers on the PC, also for Razer products
  that still need Synapse (headsets, Chroma accessories, laptops). The steps were tested one by one on
  one PC with Synapse 4.0.896; the script as a whole has only been run as a dry run.
  Synapse 3 and older use different installers and are not handled.

  Dry run by default: prints what it would do. Pass -Apply to change the system (asks to type REMOVE,
  or add -Yes). Run elevated.

  1. stop Synapse processes
  2. run the component uninstallers silently (RazerInstaller.exe /silent only spawns them and exits)
  3. delete Razer driver packages (devices fall back to the standard Windows HID drivers)
  4. delete Razer kernel driver services, only if no device or device class still uses them as a filter
  5. delete folders, registry keys, the autostart entry and firewall rules
.EXAMPLE
  .\remove-synapse.ps1          # dry run
  .\remove-synapse.ps1 -Apply
#>
param([switch]$Apply, [switch]$Yes)
$ErrorActionPreference = 'Continue'
if ($Apply -and -not $Yes) {
  Write-Warning 'This removes all Razer software, services and drivers (experimental, see the header).'
  if ((Read-Host 'Type REMOVE to continue') -cne 'REMOVE') { 'Aborted, nothing changed.'; exit 1 }
}
function Do-It([string]$what, [scriptblock]$action) {
  if ($Apply) { "  [do]   $what"; & $action } else { "  [plan] $what" }
}

'--- 1. processes'
foreach ($p in Get-Process RazerAppEngine, RzEngineMon -ErrorAction SilentlyContinue) {
  Do-It "stop $($p.ProcessName) ($($p.Id))" { Stop-Process -Id $p.Id -Force }
}

'--- 2. component uninstallers'
foreach ($c in 'Razer Synapse', 'RazerAppEngine Upgrade', 'RazerAppEngine') {
  $d = Join-Path $env:SystemRoot "Installer\Razer\$c"
  if (-not (Test-Path "$d\uninstall.exe")) { continue }
  Do-It "uninstall $c" {
    $proc = Start-Process "$d\uninstall.exe" -ArgumentList "`"/U:$d\uninstall.xml`" /S" -PassThru
    if (-not $proc.WaitForExit(300000)) { "         still running after 300 s" } else { "         exit $($proc.ExitCode)" }
  }
}

'--- 3. driver packages'
foreach ($drv in Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -match '^rz' -or $_.ProviderName -match 'Razer' }) {
  $name = Split-Path $drv.OriginalFileName -Leaf
  Do-It "delete $($drv.Driver) ($name, $($drv.ClassName))" { pnputil /delete-driver $drv.Driver /uninstall /force | Select-Object -Last 1 }
}

'--- 4. kernel driver services'
$filters = @()
foreach ($k in Get-ChildItem HKLM:\SYSTEM\CurrentControlSet\Control\Class -ErrorAction SilentlyContinue) {
  $p = Get-ItemProperty $k.PSPath
  $filters += $p.UpperFilters + $p.LowerFilters
}
foreach ($k in Get-ChildItem HKLM:\SYSTEM\CurrentControlSet\Enum\USB, HKLM:\SYSTEM\CurrentControlSet\Enum\HID -Recurse -Depth 2 -ErrorAction SilentlyContinue) {
  $p = Get-ItemProperty $k.PSPath -ErrorAction SilentlyContinue
  $filters += $p.UpperFilters + $p.LowerFilters + $p.Service
}
foreach ($s in Get-CimInstance Win32_SystemDriver | Where-Object Name -match '^Rz(Common|Dev_|Udd|Dev)') {
  if ($filters -contains $s.Name) { "  [keep] $($s.Name): still referenced by a device or class"; continue }
  if ($s.State -ne 'Stopped')    { "  [keep] $($s.Name): $($s.State) (reboot, then run again)"; continue }
  $sys = Join-Path $env:SystemRoot "System32\drivers\$($s.Name).sys"
  Do-It "delete service $($s.Name) and $sys" { sc.exe delete $s.Name | Select-Object -Last 1; Remove-Item $sys -Force -ErrorAction SilentlyContinue }
}

'--- 5. files, registry, autostart, firewall'
$dirs = 'C:\Program Files\Razer', 'C:\Program Files (x86)\Razer', 'C:\ProgramData\Razer', (Join-Path $env:SystemRoot 'Installer\Razer'),
        "$env:LOCALAPPDATA\Razer", "$env:APPDATA\razerappengine", "$env:APPDATA\Synapse3"
foreach ($d in $dirs | Where-Object { Test-Path $_ }) {
  $mb = (Get-ChildItem $d -Recurse -File -Force -ErrorAction SilentlyContinue | Measure-Object Length -Sum).Sum / 1MB
  Do-It ("remove {0} ({1:N0} MB)" -f $d, $mb) { Remove-Item $d -Recurse -Force -ErrorAction SilentlyContinue }
}
foreach ($k in 'HKLM:\SOFTWARE\Razer', 'HKLM:\SOFTWARE\WOW6432Node\Razer', 'HKCU:\Software\Razer' | Where-Object { Test-Path $_ }) {
  Do-It "remove $k" { Remove-Item $k -Recurse -Force }
}
$run = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
if ((Get-ItemProperty $run).RazerAppEngine) { Do-It "remove autostart RazerAppEngine" { Remove-ItemProperty $run -Name RazerAppEngine } }
foreach ($f in Get-NetFirewallApplicationFilter | Where-Object Program -match '\\Razer\\') {
  $r = $f | Get-NetFirewallRule
  Do-It "remove firewall rule '$($r.DisplayName)'" { $r | Remove-NetFirewallRule }
}

if (-not $Apply) { "`nDry run only. Run again with -Apply to make these changes." }
