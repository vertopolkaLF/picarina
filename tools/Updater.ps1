param(
    [Parameter(Mandatory)][string]$Destination,
    [string]$Version,
    [string]$Repo,
    [switch]$Test,
    [switch]$TestFeed,
    [string]$VerifyOutput
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$oldFlags = $env:CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS
$oldVersion = $env:PICARINA_APP_VERSION
$oldRepo = $env:PICARINA_RELEASE_REPO
try {
    $env:CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS = "$oldFlags -C target-feature=+crt-static".Trim()
    if ($PSBoundParameters.ContainsKey('Version')) {
        $env:PICARINA_APP_VERSION = $Version
    }
    if ($PSBoundParameters.ContainsKey('Repo')) {
        $env:PICARINA_RELEASE_REPO = $Repo
    }

    $target = "$root\dist\updater"
    if ($target.Length -gt 58) {
        $sha = [Security.Cryptography.SHA256]::Create()
        try {
            $id = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($root))).Replace('-', '').Substring(0, 12)
        } finally {
            $sha.Dispose()
        }
        $target = Join-Path ([IO.Path]::GetTempPath()) "pp-upd-$id"
    }

    $manifest = "$root\release\updater\Cargo.toml"
    $options = @('--locked', '--release', '--target', 'x86_64-pc-windows-msvc',
        '--target-dir', $target, '--manifest-path', $manifest)
    $binDir = "$target\x86_64-pc-windows-msvc\release"

    if ($Test) {
        cargo test @options
        if ($LASTEXITCODE) { throw 'Updater tests failed' }
    }

    [void][IO.Directory]::CreateDirectory($Destination)
    if ($TestFeed) {
        cargo build @options --bin updater-testfeed
        if ($LASTEXITCODE) { throw 'Test feed compilation failed' }
        Copy-Item "$binDir\updater-testfeed.exe" (Join-Path $Destination 'Picarina.Update.exe') -Force
    } else {
        $bins = @('--bin', 'picarina-update')
        if ($VerifyOutput) { $bins += @('--bin', 'updater-verify') }
        cargo build @options @bins
        if ($LASTEXITCODE) { throw 'Updater compilation failed' }
        Copy-Item "$binDir\picarina-update.exe" (Join-Path $Destination 'Picarina.Update.exe') -Force
        if ($VerifyOutput) {
            [void][IO.Directory]::CreateDirectory((Split-Path -Parent $VerifyOutput))
            Copy-Item "$binDir\updater-verify.exe" $VerifyOutput -Force
        }
    }
} finally {
    $env:CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS = $oldFlags
    if ($null -eq $oldVersion) { Remove-Item Env:PICARINA_APP_VERSION -ErrorAction SilentlyContinue }
    else { $env:PICARINA_APP_VERSION = $oldVersion }
    if ($null -eq $oldRepo) { Remove-Item Env:PICARINA_RELEASE_REPO -ErrorAction SilentlyContinue }
    else { $env:PICARINA_RELEASE_REPO = $oldRepo }
}
