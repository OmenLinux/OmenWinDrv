#Requires -RunAsAdministrator
# Installs the OmenRgbKeyboard service and the Omen key agent.
# Works from a release zip (programs next to this script) or a source folder
# after build.cmd. -Source names another folder holding the two .exe files.
param([string]$Source, [switch]$PauseOnError)

# The GUI opens its own window for this script: keep errors readable.
function Stop-Install($message) {
    Write-Host $message -ForegroundColor Red
    if ($PauseOnError) { Read-Host 'Press Enter to close' | Out-Null }
    exit 1
}
trap { Stop-Install "Installation failed: $_" }

if (-not $Source) {
    $Source = $PSScriptRoot
    if (-not (Test-Path (Join-Path $Source 'omenrgb.exe'))) { $Source = Join-Path $PSScriptRoot 'build' }
}

$ErrorActionPreference = 'Stop'
$name = 'OmenRgbKeyboard'
$target = Join-Path $env:ProgramFiles $name
$runKey = 'HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Run'

foreach ($exe in 'omenrgb.exe', 'omen-key-agent.exe') {
    if (-not (Test-Path (Join-Path $Source $exe))) { throw "$exe not found in $Source. Run build.cmd first." }
}

# Upgrade in place.
if (Get-Service $name -ErrorAction SilentlyContinue) { Stop-Service $name -Force }
Get-Process omen-key-agent -ErrorAction SilentlyContinue | Stop-Process -Force

# Program Files, so that only administrators can replace what runs as SYSTEM.
New-Item -ItemType Directory -Force $target | Out-Null
Copy-Item (Join-Path $Source 'omenrgb.exe'), (Join-Path $Source 'omen-key-agent.exe') $target -Force

$binary = '"{0}" service' -f (Join-Path $target 'omenrgb.exe')
if (-not (Get-Service $name -ErrorAction SilentlyContinue)) {
    New-Service -Name $name -BinaryPathName $binary -DisplayName 'OMEN RGB Keyboard and Fan Control' `
        -Description 'Keyboard lighting, fan and power control for HP OMEN laptops.' `
        -StartupType Automatic -DependsOn Winmgmt | Out-Null
}
sc.exe failure $name reset= 86400 actions= restart/5000/restart/30000/restart/60000 | Out-Null

Set-ItemProperty $runKey -Name 'OmenKeyAgent' -Value ('"{0}"' -f (Join-Path $target 'omen-key-agent.exe'))

Write-Host 'On its first start the service runs both fans at full speed for about 20 seconds to measure them.'
Start-Service $name
Start-Sleep -Seconds 2
if ((Get-Service $name).Status -ne 'Running') {
    Stop-Install "The service did not stay running. See $env:ProgramData\$name\driver.log and the README."
}
# Through Explorer, so the agent does not inherit this window's admin rights.
Start-Process explorer.exe -ArgumentList ('"{0}"' -f (Join-Path $target 'omen-key-agent.exe'))
& (Join-Path $target 'omenrgb.exe') status
Write-Host 'Installed. Quit or uninstall OMEN Gaming Hub, which writes to the same firmware settings.'
