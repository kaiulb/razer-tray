# Start razer-tray in the interactive desktop session of the current user (works from an SSH session),
# via a temporary scheduled task. Passes --autostart so the app registers its HKCU Run entry.
param([string]$Exe = 'C:\Program Files\RazerTray\razer-tray.exe')
$ErrorActionPreference = 'Stop'
$user = "$env:USERDOMAIN\$env:USERNAME"
Get-Process razer-tray -ErrorAction SilentlyContinue | Stop-Process -Force
$a = New-ScheduledTaskAction -Execute $Exe -Argument '--autostart'
$p = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName 'RazerTray-launch' -Action $a -Principal $p -Force | Out-Null
Start-ScheduledTask -TaskName 'RazerTray-launch'
Start-Sleep -Seconds 6
Unregister-ScheduledTask -TaskName 'RazerTray-launch' -Confirm:$false
Get-Process razer-tray | Select-Object Id, SessionId,
  @{n = 'WS_MB'; e = { [math]::Round($_.WorkingSet64 / 1MB, 1) } },
  @{n = 'Priv_MB'; e = { [math]::Round($_.PrivateMemorySize64 / 1MB, 1) } } | Format-Table -AutoSize
'--- log'
Get-Content "$env:APPDATA\RazerTray\razer-tray.log" -Tail 20
'--- ini'
Get-Content "$env:APPDATA\RazerTray\razer-tray.ini"
'--- Run key'
(Get-ItemProperty HKCU:\Software\Microsoft\Windows\CurrentVersion\Run).RazerTray
