# Create Desktop and Start Menu shortcuts for Shadowrun (Native) with the
# packaged Shadowrun icon. Run from a Windows release package root:
#   powershell -NoProfile -ExecutionPolicy Bypass -File .\create-shortcut.ps1
$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent $MyInvocation.MyCommand.Path
$Launcher = Join-Path $Root "launch-hidden.vbs"
$Icon = Join-Path $Root "enhanced\Shadowrun Icon.ico"
if (!(Test-Path $Launcher)) {
    throw "Missing launcher script: $Launcher"
}
if (!(Test-Path $Icon)) {
    throw "Missing shortcut icon: $Icon"
}
$WScript = Join-Path $env:WINDIR "System32\wscript.exe"
$Desktop = [Environment]::GetFolderPath("Desktop")
$StartMenu = Join-Path $env:APPDATA "Microsoft\Windows\Start Menu\Programs"
if (!(Test-Path $StartMenu)) {
    New-Item -ItemType Directory -Path $StartMenu -Force | Out-Null
}

function New-ShadowrunShortcut([string]$LinkPath) {
    $shell = New-Object -ComObject WScript.Shell
    $sc = $shell.CreateShortcut($LinkPath)
    $sc.TargetPath = $WScript
    $sc.Arguments = '"' + $Launcher + '"'
    $sc.WorkingDirectory = $Root
    $sc.IconLocation = $Icon + ",0"
    $sc.Description = "Shadowrun (USA) SNES - Native Port"
    $sc.WindowStyle = 1
    $sc.Save()
}

$desktopLink = Join-Path $Desktop "Shadowrun (Native).lnk"
$startLink = Join-Path $StartMenu "Shadowrun (Native).lnk"
New-ShadowrunShortcut $desktopLink
New-ShadowrunShortcut $startLink
Write-Host "Created desktop shortcut: $desktopLink"
Write-Host "Created Start Menu shortcut: $startLink"
