param([switch]$Check)
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Drawing
$root = Split-Path -Parent $PSScriptRoot
$exe = Join-Path $root 'dist\font-preview.exe'
$binary = Get-Item -LiteralPath $exe -ErrorAction SilentlyContinue
$inputs = Get-ChildItem -LiteralPath "$root\src","$root\native","$root\package.blood","$root\package.lock","$PSScriptRoot\Build.ps1" -File
if ($Check -or !$binary -or ($inputs | Where-Object { $_.LastWriteTimeUtc -gt $binary.LastWriteTimeUtc })) {
    Push-Location $root
    try {
        if ($Check) {
            blood test 'picarina.font picker keeps independent faces and compares temporarily'
            if ($LASTEXITCODE) { throw 'Font picker tests failed' }
        }
        & "$PSScriptRoot\Build.ps1" -Lab fontlab -Output $exe
        if ($LASTEXITCODE) { throw 'Font Lab build failed' }
    } finally {
        Pop-Location
    }
}

$collection = [Drawing.Text.InstalledFontCollection]::new()
try {
    $fonts = [string[]]@($collection.Families | ForEach-Object { $_.Name } | Sort-Object -Unique)
} finally { $collection.Dispose() }
if ($fonts.Count -lt 2) { throw 'No system fonts found' }
if ($Check) {
    Write-Output "Verified $($fonts.Count) installed families"
    return
}

function Start-FontLabWindow([string]$Arguments) {
    $launch = [Diagnostics.ProcessStartInfo]::new($exe, $Arguments)
    $launch.UseShellExecute = $false
    $launch.CreateNoWindow = $true
    $launch.WorkingDirectory = $root
    [Diagnostics.Process]::Start($launch)
}
$utf8 = [Text.UTF8Encoding]::new($false)
$file = [IO.Path]::GetTempFileName()
$inventory = [IO.Path]::GetTempFileName()
$preview = $picker = $null
try {
    [IO.File]::WriteAllLines($inventory, $fonts, $utf8)
    [IO.File]::WriteAllText($file, (@("-", "-", 0) -join [char]9), $utf8)
    $preview = Start-FontLabWindow ('--font-lab "' + $file + '"')
    $picker = Start-FontLabWindow ('--font-controls "' + $file + '" "' + $inventory + '"')
    while (!$preview.HasExited -and !$picker.HasExited) { Start-Sleep -Milliseconds 200 }
} finally {
    Remove-Item -LiteralPath $inventory -ErrorAction SilentlyContinue
    if ($picker) { [void]$picker.WaitForExit(3000) }
    [IO.File]::WriteAllText($file, 'quit', $utf8)
    if ($preview) { [void]$preview.WaitForExit(3000) }
    Remove-Item -LiteralPath $file -ErrorAction SilentlyContinue
}
if ($preview.ExitCode -or $picker.ExitCode) { throw 'Font Lab closed unexpectedly' }
