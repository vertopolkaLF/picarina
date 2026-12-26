# Build a demand-loaded .NET Framework client. No runtime installation or NuGet restore.
param([Parameter(Mandatory)][string]$Destination, [switch]$Test)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$dest = [IO.Directory]::CreateDirectory($ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)).FullName
$vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
$compiler = & $vswhere -latest -products '*' -find 'MSBuild\Current\Bin\Roslyn\csc.exe' | Select-Object -First 1
$ref = "${env:ProgramFiles(x86)}\Reference Assemblies\Microsoft\Framework"
$fx = "$ref\.NETFramework\v4.8"
$winmd = Get-ChildItem "${env:ProgramFiles(x86)}\Windows Kits\10\UnionMetadata\10.*\Windows.winmd" |
    Sort-Object { [version]$_.Directory.Name } -Descending | Select-Object -First 1
if (!$compiler -or !$winmd -or !(Test-Path "$fx\PresentationFramework.dll")) {
    throw 'Install Visual Studio Roslyn, .NET Framework 4.8 targeting pack and Windows 10 SDK for Picarina Studio.'
}
$options = @('/nologo','/noconfig','/nostdlib+','/platform:x64','/langversion:9','/optimize+','/deterministic','/utf8output',
    '/codepage:65001',"/win32icon:$root\assets\app.ico", "/win32manifest:$root\studio\Studio.manifest",
    "/resource:$root\assets\studio.svg,icons.svg", "/resource:$root\studio\Theme.xaml,theme.xaml",
    "/r:$($winmd.FullName)", "/r:$ref\.NETCore\v4.5\System.Runtime.WindowsRuntime.dll")
foreach ($lib in @('mscorlib','System','System.Core','System.Data','System.Xml','System.Xml.Linq','System.Web.Extensions',
    'System.Drawing','System.Windows.Forms','System.Security','System.Xaml','System.IO.Compression','System.Net.Http',
    'WindowsBase','PresentationCore','PresentationFramework','ReachFramework','System.Printing',
    'Facades\System.Runtime','Facades\System.Threading.Tasks','Facades\System.Runtime.InteropServices.WindowsRuntime')) {
    $options += "/r:$fx\$lib.dll"
}
$sources = (Get-ChildItem -Path "$root\studio\*.cs" -File | Sort-Object Name).FullName
if ($Test) {
    # Keep persisted shortcut IDs, localized strings and the two dispatchers in sync.
    $native = [IO.File]::ReadAllText("$root\native\studio.h")
    $labels = [IO.File]::ReadAllText("$root\src\studio.blood")
    $dispatch = [IO.File]::ReadAllText("$root\studio\Program.cs")
    $tasks = [regex]::Matches($native, '\{L"([^"]+)", L"([^"]+)", L"[^"]+"\}, // (\d+)')
    if (!$tasks.Count) { throw 'No capture commands found' }
    for ($i=0; $i -lt $tasks.Count; ++$i) {
        $task = $tasks[$i]
        $id = $i + 1
        $verb = $task.Groups[1].Value
        $label = $task.Groups[2].Value.TrimEnd('.')
        if ([int]$task.Groups[3].Value -ne $id -or !$labels.Contains(('{0}u32 => "{1}"' -f $id,$label))) {
            throw "Mismatched capture command $id ($verb)"
        }
        if ($verb -notmatch '^workflow-[1-3]$' -and !$dispatch.Contains(('case "{0}":' -f $verb))) {
            throw "Missing Studio dispatcher for $verb"
        }
    }
    Write-Output "Verified $($tasks.Count) Studio command IDs, labels and handlers"
    & $compiler @options "/resource:$root\codecs\src\capture_defaults.json,capture_defaults.json" /target:exe /main:Picarina.Studio.Tests "/out:$dest\StudioTests.exe" @sources "$root\release\StudioTests.cs" "$root\release\StudioLiveTests.cs"
    if ($LASTEXITCODE) { throw 'Studio test build failed' }
    & "$dest\StudioTests.exe"
    if ($LASTEXITCODE) { throw 'Studio tests failed' }
}
& $compiler @options /target:winexe /main:Picarina.Studio.Program "/out:$dest\Picarina.Studio.exe" @sources
if ($LASTEXITCODE) { throw 'Studio build failed' }
& "$PSScriptRoot\CheckWindowsApp.ps1" -Exe "$dest\Picarina.Studio.exe"
