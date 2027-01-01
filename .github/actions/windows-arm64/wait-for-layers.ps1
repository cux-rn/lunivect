# Wait until the debug layers of Direct3D, which action.yml has a task install, are there. SPDX-License-Identifier: MIT
$until = (Get-Date).AddMinutes(12)
while ((Get-ScheduledTask lnv-layers).State -in 'Running', 'Queued' -and (Get-Date) -lt $until) { Start-Sleep 5 }
$files = "$env:SystemRoot\System32\d3d11_3SDKLayers.dll", "$env:SystemRoot\System32\d3d12SDKLayers.dll"
if ($files | Where-Object { -not (Test-Path $_) }) {
    Get-Content "$env:RUNNER_TEMP\layers.log" -Tail 15 -ErrorAction SilentlyContinue
    throw "The debug layers of Direct3D were not installed: the task is $((Get-ScheduledTask lnv-layers).State)"
}
"the debug layers are there"
& "$PSScriptRoot/clear-desktop.ps1"     # again: Windows had some minutes to open something
