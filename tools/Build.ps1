# Build Picarina against the locked Blood UI with a CPU-only Windows renderer.
# The shared package cache remains immutable. Plain 'blood build' remains the
# stock D3D12 reference for regression tests.
param([string]$Output = "dist\picarina.exe")
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$work = $null
$target = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Output)
$utf8 = [Text.UTF8Encoding]::new($false)
function Replace-HostFragment([string]$Text, [string]$From, [string]$To) {
    if ($Text.IndexOf($From) -lt 0 -or $Text.IndexOf($From) -ne $Text.LastIndexOf($From)) {
        throw "Blood UI changed. Review the Windows renderer integration at '$From'."
    }
    $Text.Replace($From, $To)
}
Push-Location $root
try {
    blood pkg fetch --frozen
    if ($LASTEXITCODE) { throw 'Unable to verify locked packages' }
    $parent = [IO.Directory]::CreateDirectory("$root\dist").FullName
    $work = [IO.Directory]::CreateDirectory("$parent\cpu-$([Guid]::NewGuid().ToString('N'))").FullName
    [void][IO.Directory]::CreateDirectory("$work\app")
    Copy-Item src,native "$work\app" -Recurse
    $app = [IO.File]::ReadAllText("$root\package.blood").Replace(', source: .Blood','')
    $app = $app.Replace(', allow_callbacks: ["blood_ui_live_relayout_cb"]','')
    [IO.File]::WriteAllText("$work\app\package.blood",$app,$utf8)
    $members = @('"app"')
    $lock = [IO.File]::ReadAllText("$root\package.lock")
    foreach ($dep in [regex]::Matches($lock,'(?s)LockedDep\s*\{([^}]*)\}')) {
        $spec = $dep.Groups[1].Value
        if ($spec -notmatch 'hash: "blake3:([a-f0-9]{64})"') { throw 'Missing dependency hash' }
        $cache = "$root\.blood\pkgs\$($Matches[1])"
        if ($spec -notmatch 'path: "(pkg/(?:[a-z_]+/)*[a-z_]+)"') { throw 'Unexpected dependency path' }
        $path = $Matches[1]
        $members += '"'+$path+'"'
        $dir = [IO.Directory]::CreateDirectory("$work\$path").FullName
        Copy-Item "$cache\*" $dir -Recurse -Force
        # verify is only a test dependency of the upstream workspace.
        $pkg = [IO.File]::ReadAllText("$dir\package.blood").Replace('test_deps: [Dep { name: "verify" }]','')
        [IO.File]::WriteAllText("$dir\package.blood",$pkg,$utf8)
    }
    $workspace = 'Workspace { members: [' + ($members -join ', ') + '] }'
    [IO.File]::WriteAllText("$work\workspace.blood",$workspace,$utf8)
    $ui = "$work\pkg\ui"
    Copy-Item native\software.c "$ui\win\software.c"
    $pkg = [IO.File]::ReadAllText("$ui\package.blood")
    $pkg = Replace-HostFragment $pkg 'win/d3d12_win.c' 'win/software.c'
    $pkg = Replace-HostFragment $pkg '"d3d12", "dxgi", "dwrite", "dcomp",' '"dwrite",'
    $pkg = Replace-HostFragment $pkg '"-DCOBJMACROS"' '"-DCOBJMACROS", "-O3"'
    [IO.File]::WriteAllText("$ui\package.blood",$pkg,$utf8)

    # The host must give the renderer an HWND, preserve per-pixel alpha on
    # panels and repaint exposed settings from the last DIB on WM_PAINT.
    $shell = [IO.File]::ReadAllText("$ui\win\shell_win.c")
    $shell = Replace-HostFragment $shell 'bool try_dcomp = SUCCEEDED(DCompositionCreateDevice(NULL, &DCOMP_IID_Device, (void **)&dcomp_dev)) && dcomp_dev != NULL;' 'bool try_dcomp = false;'
    $shell = Replace-HostFragment $shell 'ex_base |= WS_EX_TOPMOST | WS_EX_TOOLWINDOW;' 'ex_base |= WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED;'
    $shell = Replace-HostFragment $shell 'if (!use_dcomp && s->ignores_mouse)' 'if (!use_dcomp && !s->is_panel && !s->is_overlay && s->ignores_mouse)'
    $shell = Replace-HostFragment $shell 'case WM_APP_WAKE:' @'
case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            extern void pp_software_paint(UiGpu *, HDC, const RECT *);
            if (dc && s->gpu) pp_software_paint(s->gpu, dc, &ps.rcPaint);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_APP_WAKE:
'@
    [IO.File]::WriteAllText("$ui\win\shell_win.c",$shell,$utf8)
    [void][IO.Directory]::CreateDirectory((Split-Path -Parent $target))
    & "$PSScriptRoot\Codecs.ps1" -Destination (Split-Path -Parent $target)
    & "$PSScriptRoot\Studio.ps1" -Destination (Split-Path -Parent $target)
    Push-Location $work
    try {
        blood build picarina.main --release -o $target
        if ($LASTEXITCODE) { throw 'Blood build failed' }
        & "$PSScriptRoot\CheckWindowsApp.ps1" -Exe $target
    } finally { Pop-Location }
} finally {
    Pop-Location
    if ($work -and $parent -and (Split-Path -Parent $work) -eq $parent -and
        (Split-Path -Leaf $work) -match '^cpu-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $work -Recurse -Force
    }
}
