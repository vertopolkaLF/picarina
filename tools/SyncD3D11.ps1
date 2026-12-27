# Copy the reusable source distribution only. The application's shader variants
# are compiled in the temporary UI workspace, so the stock bytecode is omitted.
param([Parameter(Mandatory)][string]$Source, [switch]$Check)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$sourceDir = (Resolve-Path -LiteralPath "$Source\pkg\ui\native").ProviderPath
$dest = Join-Path $root 'vendor\blood-ui-d3d11'
if (!$Check) { [void][IO.Directory]::CreateDirectory($dest) }
$files = @('LICENSE', 'BLOOD-LICENSE.txt', 'Compile.ps1', 'ui11.hlsl', 'd3d11_win.c',
           'device.h', 'draw.h', 'images.h', 'sync.h', 'targets.h', 'scene_memory.h', 'ui_limits.inc',
           'ui_ownership.inc', 'ui_recovery.inc', 'ui_layers.inc', 'ui_scene.inc', 'ui_inspect.inc')
foreach ($file in $files) {
    $src = Join-Path $sourceDir $file
    $dst = Join-Path $dest $file
    if (!$Check) { Copy-Item -LiteralPath $src -Destination $dst -Force }
    if ((Get-FileHash -LiteralPath $src).Hash -ne (Get-FileHash -LiteralPath $dst).Hash) {
        throw "The vendored renderer differs in $file"
    }
}
$extra = Get-ChildItem -LiteralPath $dest -File | Where-Object { $_.Name -notin $files }
if ($extra) { throw "Review unrecognized renderer files: $($extra.Name -join ', ')" }
Write-Host "Verified $($files.Length) files from blood-ui-d3d11."
