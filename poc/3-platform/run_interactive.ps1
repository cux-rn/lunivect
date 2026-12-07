# SPDX-License-Identifier: MIT
# Interactive launcher for PoC-3 Windows 11 owner verification (IME, custom titlebar, Snap Layouts, DPI).
# Usage:
#   .\poc\3-platform\run_interactive.ps1             # launch scenarios 1..4 sequentially
#   .\poc\3-platform\run_interactive.ps1 -Scenario 3 # launch a single scenario (1..4)

param(
    [ValidateSet("all", "1", "2", "3", "4")]
    [string]$Scenario = "all",
    [string]$BuildDir = "build/win-msvc-release",
    [string]$LogDir = "build/poc3-logs"
)

$repoRoot = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$binDir = Join-Path $repoRoot (Join-Path $BuildDir "poc\3-platform")
$win32Exe = Join-Path $binDir "poc3_win32.exe"
$sdl3Exe = Join-Path $binDir "poc3_sdl3.exe"
$outLogDir = Join-Path $repoRoot $LogDir

foreach ($exe in @($win32Exe, $sdl3Exe)) {
    if (-not (Test-Path $exe)) {
        Write-Error "Missing executable: $exe`nBuild first with:`n  cmake --preset win-msvc-release -DLNV_BUILD_POC=ON`n  cmake --build build/win-msvc-release --target poc3_win32 poc3_sdl3"
        exit 1
    }
}

New-Item -ItemType Directory -Force -Path $outLogDir | Out-Null

$cases = @(
    @{
        Id = "1"
        Title = "Win32 native baseline (custom titlebar + HTMAXBUTTON Snap Layouts + IMM32 + Raw Input)"
        Exe = $win32Exe
        Args = @("--log", (Join-Path $outLogDir "1_win32_native.log"))
    },
    @{
        Id = "2"
        Title = "SDL3 3.4.22 pure hit-test (borderless + SDL_SetWindowHitTest + IME_IMPLEMENTED_UI=composition)"
        Exe = $sdl3Exe
        Args = @("--titlebar=sdl", "--ime-hint=composition", "--log", (Join-Path $outLogDir "2_sdl3_hittest_comp.log"))
    },
    @{
        Id = "3"
        Title = "SDL3 3.4.22 + Win32 subclass (HTMAXBUTTON Snap Layouts + IME_IMPLEMENTED_UI=composition)"
        Exe = $sdl3Exe
        Args = @("--titlebar=sdl-subclass", "--ime-hint=composition", "--log", (Join-Path $outLogDir "3_sdl3_subclass_comp.log"))
    },
    @{
        Id = "4"
        Title = "SDL3 3.4.22 default IME (native chrome + no IME_IMPLEMENTED_UI, matches current backend_sdl3.c)"
        Exe = $sdl3Exe
        Args = @("--titlebar=native", "--ime-hint=none", "--log", (Join-Path $outLogDir "4_sdl3_default_ime.log"))
    }
)

foreach ($c in $cases) {
    if ($Scenario -ne "all" -and $Scenario -ne $c.Id) { continue }
    Write-Host ""
    Write-Host "=== Scenario $($c.Id): $($c.Title) ===" -ForegroundColor Cyan
    Write-Host "Command: $($c.Exe) $($c.Args -join ' ')"
    & $c.Exe @($c.Args)
    Write-Host "Exited with code $LASTEXITCODE. Log written to: $($c.Args[-1])" -ForegroundColor Green
}
