#Requires -RunAsAdministrator
# Removes the service and agent. -Purge also deletes saved settings.
param([switch]$Purge)

$ErrorActionPreference = 'Stop'
$name = 'OmenRgbKeyboard'

if (Get-Service $name -ErrorAction SilentlyContinue) {
    # Never leave the NVIDIA GPU disabled with nothing left to switch it on.
    $cli = Join-Path $env:ProgramFiles "$name\omenrgb.exe"
    if ((Get-Service $name).Status -ne 'Running') { Start-Service $name -ErrorAction SilentlyContinue; Start-Sleep -Seconds 2 }
    if ((Test-Path $cli) -and ("$(& $cli get gpu/status)" -match 'next=integrated')) {
        & $cli set gpu/mode hybrid
        if ($LASTEXITCODE -ne 0) { Write-Warning 'Could not re-enable the NVIDIA GPU. Enable it in Device Manager.' }
    }
    Stop-Service $name -Force   # hands the fans back to the firmware
    sc.exe delete $name | Out-Null
}
Get-Process omen-key-agent -ErrorAction SilentlyContinue | Stop-Process -Force
Remove-ItemProperty 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run' -Name 'OmenKeyAgent' -ErrorAction SilentlyContinue
Start-Sleep -Seconds 1
Remove-Item (Join-Path $env:ProgramFiles $name) -Recurse -Force -ErrorAction SilentlyContinue
if ($Purge) { Remove-Item (Join-Path $env:ProgramData $name) -Recurse -Force -ErrorAction SilentlyContinue }
Write-Host 'Uninstalled.'
