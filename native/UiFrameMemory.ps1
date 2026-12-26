param([Parameter(Mandatory)][string]$Ui)

$path = (Resolve-Path -LiteralPath (Join-Path $Ui 'window/core.blood') -ErrorAction Stop).ProviderPath
if ($path -match '[\\/]\.blood[\\/]pkgs[\\/]') {
    throw 'UiFrameMemory requires a temporary copy of pkg/ui.'
}

# ShellCore sizes buffers before every encode and keeps the capacity for later
# frames. Leave FrameBuffers.new intact for callers that push directly.
$source = [IO.File]::ReadAllText($path)
$old = 'fb: ui.engine.FrameBuffers.new()'
$new = 'fb: ui.engine.FrameBuffers.empty()'
if ($source -cnotmatch 'c\.fb\.ensure_for\(decl, shown\)\s+ui\.engine\.encode_gpu\(decl, shown, c\.theme, mut c\.fb\)' -or
    [regex]::Matches($source, [regex]::Escape($old)).Count -ne 1) {
    throw 'Blood ShellCore changed. Check frame buffer sizing before applying UiFrameMemory.'
}
[IO.File]::WriteAllText($path, $source.Replace($old, $new), [Text.UTF8Encoding]::new($false))
