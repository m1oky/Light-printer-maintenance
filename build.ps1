<#
.SYNOPSIS
    Builds Light Printer Maintenance v2 via CMake on Windows.
.PARAMETER Config
    Build configuration: Release (default) or Debug.
.PARAMETER Generator
    Optional CMake generator (e.g., "Visual Studio 17 2022", "Ninja", "MinGW Makefiles").
.PARAMETER Clean
    Removes the build directory before configuring.
#>
[CmdletBinding()]
param(
    [ValidateSet("Release", "Debug")]
    [string]$Config = "Release",
    [string]$Generator = "",
    [switch]$Clean
)

$ErrorActionPreference = "Stop"

$ProjectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$BuildDir = Join-Path $ProjectRoot "build"

if (-not (Get-Command cmake -ErrorAction SilentlyContinue)) {
    Write-Error "CMake was not found in PATH. Install CMake 3.16+ and restart your terminal."
    exit 1
}

if ($Clean -and (Test-Path $BuildDir)) {
    Write-Host "[build] Cleaning build directory..." -ForegroundColor Yellow
    Remove-Item -Recurse -Force $BuildDir
}

$ConfigureArgs = @("-S", $ProjectRoot, "-B", $BuildDir)
if (-not [string]::IsNullOrWhiteSpace($Generator)) {
    $ConfigureArgs += @("-G", $Generator)
}

$ConfigureArgs += "-DCMAKE_BUILD_TYPE=$Config"

Write-Host "[build] Configuring CMake ($Config)..." -ForegroundColor Cyan
& cmake @ConfigureArgs
if ($LASTEXITCODE -ne 0) {
    Write-Error "CMake configuration failed (exit code $LASTEXITCODE)."
    exit $LASTEXITCODE
}

Write-Host "[build] Building target ($Config)..." -ForegroundColor Cyan
& cmake --build $BuildDir --config $Config --parallel
if ($LASTEXITCODE -ne 0) {
    Write-Error "Build failed (exit code $LASTEXITCODE)."
    exit $LASTEXITCODE
}

$Candidates = @(
    (Join-Path $BuildDir "$Config\light_printer_maintenance.exe"),
    (Join-Path $BuildDir "light_printer_maintenance.exe")
)

$ExePath = $Candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
if ($ExePath) {
    Write-Host "[OK] Build succeeded: $ExePath" -ForegroundColor Green
} else {
    Write-Warning "Build finished, but light_printer_maintenance.exe was not found in standard output paths."
}