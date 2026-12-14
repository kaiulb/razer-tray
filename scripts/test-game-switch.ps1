<#
.SYNOPSIS
  End-to-end test of the in-game polling switch while razer-tray is running.
.DESCRIPTION
  Starts fakegame.exe (a plain window) under the name of a game from NVIDIA's profile list in the
  interactive desktop session, prints the live/stored polling rates during and after, then cleans up.
  Works from an elevated SSH session too (uses a temporary Interactive scheduled task).
#>
param(
  [string]$FakeGame = "$PSScriptRoot\..\bin\tools\fakegame.exe",
  [string]$Ctl = 'C:\Program Files\RazerTray\razerctl.exe',
  [string]$GameName = 'witcher3.exe',
  [int]$Seconds = 25,
  [switch]$FolderRule          # test the game-folder rule: fake game under ...\steamapps\common\ with a name NVIDIA does not list
)
$ErrorActionPreference = 'Stop'
$root = Join-Path $env:TEMP 'razer-tray-test'
$dir = $root
if ($FolderRule) { $dir = Join-Path $root 'steamapps\common\FolderRuleTest'; if ($GameName -eq 'witcher3.exe') { $GameName = 'folderrule-test.exe' } }
New-Item -ItemType Directory -Force $dir | Out-Null
Copy-Item $FakeGame (Join-Path $dir $GameName) -Force

$user = "$env:USERDOMAIN\$env:USERNAME"
$a = New-ScheduledTaskAction -Execute (Join-Path $dir $GameName) -Argument "$Seconds"
$p = New-ScheduledTaskPrincipal -UserId $user -LogonType Interactive -RunLevel Limited
Register-ScheduledTask -TaskName 'RazerTray-fakegame' -Action $a -Principal $p -Force | Out-Null
Start-ScheduledTask -TaskName 'RazerTray-fakegame'
try {
  Start-Sleep -Seconds 12
  '=== during "game"'
  & $Ctl status | Select-String 'Razer|polling'
  $proc = [IO.Path]::GetFileNameWithoutExtension($GameName)
  while (Get-Process $proc -ErrorAction SilentlyContinue) { Start-Sleep -Seconds 1 }
  Start-Sleep -Seconds 9
  '=== after "game"'
  & $Ctl status | Select-String 'Razer|polling'
} finally {
  Unregister-ScheduledTask -TaskName 'RazerTray-fakegame' -Confirm:$false
  Remove-Item $root -Recurse -Force
}
'=== razer-tray log'
Get-Content "$env:APPDATA\RazerTray\razer-tray.log" -Tail 8
