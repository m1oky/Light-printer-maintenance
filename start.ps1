<#
.SYNOPSIS
    Launches Light Printer Maintenance v2 with UTF-8 console code page.
.DESCRIPTION
    Locates the compiled light_printer_maintenance.exe (running build.ps1 if missing)
    and forwards any remaining CLI arguments to the application.
#>
[CmdletBinding()]
param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [switch]$Rebuild,
    [Parameter(ValueFromRemainingArguments = $true)]
    [string[]]$AppArgs
)

$ErrorActionPreference = "Stop"
chcp 65001 | Out-Null

$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $ProjectRoot "build"

function Resolve-ExePath {
    $paths = @(
        (Join-Path $BuildDir "$Config\light_printer_maintenance.exe"),
        (Join-Path $BuildDir "light_printer_maintenance.exe")
    )
    return ($paths | Where-Object { Test-Path $_ } | Select-Object -First 1)
}

$ExePath = Resolve-ExePath
if ($Rebuild -or -not $ExePath) {
    Write-Host "[start] Executable missing or rebuild requested. Running build.ps1..." -ForegroundColor Cyan
    & (Join-Path $ProjectRoot "build.ps1") -Config $Config
    if ($LASTEXITCODE -ne 0) {
        exit $LASTEXITCODE
    }
    $ExePath = Resolve-ExePath
}

if (-not $ExePath) {
    Write-Error "Unable to locate light_printer_maintenance.exe after build."
    exit 1
}

Write-Host "[start] Launching: $ExePath $($AppArgs -join ' ')" -ForegroundColor Green
& $ExePath @AppArgs
exit $LASTEXITCODE