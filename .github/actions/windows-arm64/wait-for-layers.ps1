# Wait until the debug layers of Direct3D, which action.yml installs in the background, are there. SPDX-License-Identifier: MIT
$until = (Get-Date).AddMinutes(20)
$files = "$env:SystemRoot\System32\d3d11_3SDKLayers.dll", "$env:SystemRoot\System32\d3d12SDKLayers.dll"
while (($files | Where-Object { -not (Test-Path $_) }) -or (Get-WindowsCapability -Online -Name 'Tools.Graphics.DirectX~~~~0.0.1.0').State -ne 'Installed') {
    if ((Get-Date) -gt $until) {
        Get-Content "$env:RUNNER_TEMP\layers.log", "$env:RUNNER_TEMP\layers.err" -ErrorAction SilentlyContinue
        throw "The debug layers of Direct3D were not installed in 20 minutes"
    }
    Start-Sleep 5
}
"the debug layers are there"
