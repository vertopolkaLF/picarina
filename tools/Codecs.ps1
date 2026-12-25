param([Parameter(Mandatory)][string]$Destination, [switch]$Test)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$oldCl = $env:_CL_
$oldPath = $env:Path
$oldGenerator = $env:CMAKE_GENERATOR
$oldFlags = $env:CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS
try {
    if (!(Get-Command perl -ErrorAction SilentlyContinue)) {
        $env:Path += ";$env:ProgramFiles\Git\usr\bin"
    }
    $env:_CL_ = "$oldCl /MT"
    $env:CMAKE_GENERATOR = 'Ninja'
    $env:CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS = "$oldFlags -C target-feature=+crt-static"
    $options = @('--locked', '--release', '--target', 'x86_64-pc-windows-msvc',
        '--target-dir', "$root\dist\codecs", '--manifest-path', "$root\codecs\Cargo.toml")
    if ($Test) {
        cargo test @options
        if ($LASTEXITCODE) { throw 'Codec tests failed' }
    }
    cargo build @options
    if ($LASTEXITCODE) { throw 'Codec build failed' }
    Copy-Item "$root\dist\codecs\x86_64-pc-windows-msvc\release\picarina_codecs.dll" $Destination -Force
    $metadata = cargo metadata --locked --offline --filter-platform x86_64-pc-windows-msvc --format-version 1 --manifest-path "$root\codecs\Cargo.toml" | ConvertFrom-Json
    if ($LASTEXITCODE) { throw 'Cannot enumerate codec dependencies' }
    $notices = foreach ($pkg in $metadata.packages) {
        if (!$pkg.source) { continue }
        "$($pkg.name) $($pkg.version) - $($pkg.license)"
        $dir = Split-Path -Parent $pkg.manifest_path
        $files = Get-ChildItem -LiteralPath $dir -File | Where-Object { $_.Name -match '^(LICENSE|COPYING|NOTICE)' }
        if ($pkg.name -in @('libaom-sys', 'libwebp-sys')) {
            $files = Get-ChildItem "$dir\vendor" -File -Recurse -Include LICENSE*,COPYING*,PATENTS*
        } elseif ($pkg.name -eq 'libavif-sys') {
            $files = Get-Item "$dir\libavif\LICENSE"
        } elseif ($pkg.name -eq 'alloc-stdlib') {
            $shared = $metadata.packages | Where-Object name -eq 'alloc-no-stdlib'
            $files = Get-Item (Join-Path (Split-Path -Parent $shared.manifest_path) 'LICENSE')
        }
        if (!$files) { throw "Missing license for $($pkg.name)" }
        foreach ($file in $files) { [IO.File]::ReadAllText($file.FullName) }
    }
    $notices += 'MingCute icons (mingcute_icon 2.9.72) - https://github.com/Richard9394/MingCute'
    $notices += [IO.File]::ReadAllText("$root\assets\viewer\LICENSE")
    $notices | Set-Content (Join-Path $Destination 'Codecs-LICENSES.txt') -Encoding UTF8
} finally {
    $env:_CL_ = $oldCl
    $env:Path = $oldPath
    $env:CMAKE_GENERATOR = $oldGenerator
    $env:CARGO_TARGET_X86_64_PC_WINDOWS_MSVC_RUSTFLAGS = $oldFlags
}
